#pragma once
#include "voxel/net/Serialize.h"
#include "voxel/net/Socket.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace voxel::net {

// Multiplayer foundation: one player hosts (a listen server) and the others join it over UDP.
//
// - Peers: the host is peer 0; joining players get ids from 1. Clients only talk to the host; the
//   host relays what is meant for everyone.
// - Messages: the game's own (a type byte and a payload), reliable (delivered once, in order per
//   sender, resent until acknowledged) or unreliable (latest-wins data).
// - Entities: replicated things (a vehicle, a projectile). Each is owned by the peer that spawned
//   it: the owner simulates it and sets its state every tick; everyone else receives that state and
//   samples it a little in the past (snapshot interpolation), so remote motion is smooth despite
//   jitter and loss. What an entity is (`kind`, spawn data, extra state bytes) is the game's.
// - Clock: time() is the host's clock on every peer (clients estimate the offset from pings), so
//   states from any peer line up.
// - Security: every packet after the handshake is encrypted and authenticated (X25519 key exchange,
//   ChaCha20-Poly1305), so nobody can read or change the traffic or replay it. Joining takes a
//   handshake token, so packets with faked sender addresses can't take player slots or make the host
//   do expensive work. With a password, only players who know it can join, and it also proves the host
//   is the real one (without one, anyone who can reach the port can join). Incoming packets, queued
//   messages and entities per player are limited, so a misbehaving peer can't flood the session; one
//   that goes over the limits is dropped.
// - Authority: the engine doesn't decide game rules. The usual pattern is that clients ask the host
//   (a message to kHostPeer) and the host decides and tells everyone (kAllPeers), so all peers see
//   world events (blasts, damage) in the same order.
using PeerId = uint16_t;
using EntityId = uint32_t; // owner peer << 16 | counter
constexpr PeerId kHostPeer = 0;
constexpr PeerId kAllPeers = 0xFFFF;
constexpr PeerId kNoPeer = 0xFFFE;

struct NetTransform {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 velocity{0.0f};        // m/s, used to interpolate (Hermite) and extrapolate
    glm::vec3 angularVelocity{0.0f}; // rad/s, world space
};

struct NetSettings {
    uint32_t protocolId = 0x56584E31; // the game's own: peers with another id are ignored
    int maxPeers = 8;                 // including the host
    float sendRate = 30.0f;           // packets per second to each connection
    float timeout = 5.0f;             // s without hearing from a peer: it's gone
    float connectTimeout = 5.0f;      // s to wait for the host to answer
    // Remote entities are shown this far behind time() at least; more when their states arrive later
    // (relayed through the host, jitter): each entity's delay adapts (entityDelay).
    float interpolationDelay = 0.1f;
    float maxExtrapolation = 0.25f;   // s past the newest state before a remote entity stops
    std::string password;             // empty: anyone who can reach the host may join
    // Limits on what a peer may make this session do.
    float maxPacketsPerSecond = 240.0f; // from one connection (more are dropped unread)
    int maxPendingReliable = 4096;      // messages queued for or from one connection: over it, it's dropped
    int maxEntitiesPerPeer = 256;
    float maxHandshakesPerSecond = 50.0f; // key exchanges the host does for newcomers
    // Testing: simulated conditions on everything this session sends.
    float simulatedLoss = 0.0f;    // 0..1
    float simulatedLatency = 0.0f; // s, one way
    float simulatedJitter = 0.0f;  // s, random extra delay
    float simulatedDuplicate = 0.0f;  // 0..1: sent twice (the copy a little later)
    float simulatedCorruption = 0.0f; // 0..1: a random bit flipped
    // Testing: sees every packet as it is sent (after encryption).
    std::function<void(const Address& to, std::span<const uint8_t> packet)> packetTap;
};

enum class NetState { Offline, Connecting, Connected, Hosting, Failed };
// Why joining failed (state() == Failed).
enum class NetFailure { None, NoAnswer, Full, WrongPassword, Socket, Crypto };

struct NetStats {
    int peers = 0;            // connected (for a client: 1 = the host)
    float rttMs = 0.0f;       // to the host (client) / average over clients (host)
    uint64_t bytesSent = 0, bytesReceived = 0;
    uint64_t packetsSent = 0, packetsReceived = 0;
    int reliablePending = 0;  // messages waiting for an acknowledgement
    int entities = 0;
    uint64_t packetsRejected = 0; // not ours, corrupted, forged, replayed or over the rate limit
};

class NetSession {
public:
    explicit NetSession(NetSettings settings = {});
    ~NetSession();
    NetSession(const NetSession&) = delete;
    NetSession& operator=(const NetSession&) = delete;

    bool host(uint16_t port);
    bool join(const Address& host);
    void disconnect(); // tells the others, then Offline

    // Call every frame (or tick) with a steadily increasing time in seconds: receives, delivers
    // callbacks, resends, sends.
    void update(double now);

    NetState state() const { return m_state; }
    NetFailure failure() const { return m_failure; }
    bool isHost() const { return m_state == NetState::Hosting; }
    bool online() const { return m_state == NetState::Hosting || m_state == NetState::Connected; }
    PeerId localPeer() const { return m_localPeer; }
    std::vector<PeerId> peers() const; // everyone else known to be in the session
    double time() const;               // the host's clock (s)
    double renderTime() const { return time() - settings.interpolationDelay; }
    uint16_t port() const { return m_socket.localPort(); }
    NetStats stats() const;

    // Game messages. Client: `to` = kHostPeer (only the host) or kAllPeers (relayed by the host to
    // everyone else). Host: a peer or kAllPeers. The sender never receives its own message.
    void send(PeerId to, uint8_t type, std::span<const uint8_t> data, bool reliable = true);
    std::function<void(PeerId from, uint8_t type, ByteReader& data)> onMessage;
    std::function<void(PeerId)> onPeerJoined, onPeerLeft;
    std::function<void()> onConnected, onDisconnected;

    // Entities owned by this peer.
    EntityId spawnEntity(uint16_t kind, std::span<const uint8_t> spawnData = {});
    void despawnEntity(EntityId id);
    // at: the shared time (time()) the state is from, when not now (e.g. the end of the last physics
    // step, so motion and time agree exactly); kept within 0.25 s before now.
    void setEntityState(EntityId id, const NetTransform& t, std::span<const uint8_t> extra = {}, double at = -1.0);
    // Remote entities, as they come and go (also the ones already there when you join).
    std::function<void(EntityId, PeerId owner, uint16_t kind, ByteReader& spawnData)> onEntitySpawned;
    std::function<void(EntityId)> onEntityDespawned;
    // Every new state of a remote entity as it arrives (newer than the last; stamped with the
    // owner's time): e.g. for the host to check that what an owner reports is possible.
    std::function<void(EntityId, PeerId owner, double t, const NetTransform&)> onEntityState;
    // A remote entity's state now, shown entityDelay() in the past so it is smooth. extra: the bytes
    // of the state used. False until its first state arrives. Local entities: their latest state.
    bool sampleEntity(EntityId id, NetTransform& out, std::vector<uint8_t>* extra = nullptr) const;
    // ... at a given shared time t instead.
    bool sampleEntity(EntityId id, double t, NetTransform& out, std::vector<uint8_t>* extra = nullptr) const;
    float entityDelay(EntityId id) const;
    static PeerId ownerOf(EntityId id) { return PeerId(id >> 16); }

    NetSettings settings;

private:
    void sendHandshake();
    bool clientHandshake(uint8_t type, std::span<const uint8_t> packet);
    bool hostHandshake(const Address& from, uint8_t type, std::span<const uint8_t> packet);
    struct Impl;
    std::unique_ptr<Impl> m;
    UdpSocket m_socket;
    NetState m_state = NetState::Offline;
    NetFailure m_failure = NetFailure::None;
    PeerId m_localPeer = kNoPeer;
};

// Snapshot interpolation of a transform: Hermite on position (using the velocities), slerp on
// rotation; past the newest state, extrapolated along the velocities for at most maxExtrapolation.
NetTransform interpolate(const NetTransform& a, double ta, const NetTransform& b, double tb, double t);

} // namespace voxel::net
