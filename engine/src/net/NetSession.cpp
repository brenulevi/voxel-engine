#include "voxel/net/NetSession.h"
#include "Crypto.h"
#include "voxel/core/Log.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <random>
#include <unordered_map>

namespace voxel::net {

namespace {
// Packet types. Every packet starts with the protocol id and the type.
//   ConnectRequest  (client, padded to kHandshakeSize): version, nonce, client public key
//   Challenge       (host, no state kept): nonce, host public key, token (an HMAC of the client's
//                   address, nonce, key and the time, so only who got it at that address can use it)
//   ConnectResponse (client): nonce, client key, token, counter 0 + a sealed proof (keys match:
//                   same password)
//   ConnectAccept   (host): nonce, counter 0 + sealed {peer id, host time}
//   ConnectDeny     (host): nonce, reason
//   Data/Disconnect (both): connection id (the nonce), counter + sealed {...}. The counter is the
//                   AEAD nonce, never reused; the receiver rejects repeats (replays).
enum : uint8_t { kConnectRequest = 1, kConnectAccept = 2, kConnectDeny = 3, kData = 4, kDisconnect = 5,
                 kChallenge = 6, kConnectResponse = 7 };
enum : uint8_t { kDenyFull = 1, kDenyPassword = 2 };
constexpr uint8_t kVersion = 1;
constexpr size_t kHandshakeSize = 256;     // requests are bigger than any answer: no amplification
constexpr size_t kSealedHeader = 4 + 1 + 8 + 8; // protocol, type, connection id, counter
constexpr double kTokenPeriod = 10.0;     // s: a handshake token is good for 10-20 s
const uint8_t kJoinProof[] = {'v', 'x', 'n', 'e', 't', '-', 'j', 'o', 'i', 'n'};
// Message kinds inside data packets (low 7 bits; bit 7 = reliable, followed by a u16 reliable id).
enum : uint8_t { kGame = 1, kSpawn = 2, kDespawn = 3, kState = 4, kPing = 5, kPong = 6, kPeer = 7 };
constexpr uint8_t kReliableBit = 0x80;
constexpr size_t kMaxPacket = 1200; // stays under typical MTUs, no IP fragmentation
constexpr size_t kMaxPlain = kMaxPacket - kSealedHeader - crypto::kTagSize;
constexpr int kSentHistory = 256;

bool seqNewer(uint16_t a, uint16_t b) { return int16_t(uint16_t(a - b)) > 0; }

struct Message {
    uint8_t kind = 0;
    std::vector<uint8_t> payload;
};

struct Snap {
    double t = 0.0;
    NetTransform tr;
    std::vector<uint8_t> extra;
};

struct Entity {
    PeerId owner = kNoPeer;
    uint16_t kind = 0;
    std::vector<uint8_t> spawnData;
    // Latest state (local entities: set by the game; remote: newest received), for sending/relaying.
    uint32_t stateSeq = 0;
    Snap latest;
    std::deque<Snap> buffer; // remote: received states by time
    float delay = -1.0f;     // remote: how far behind time() it is shown (adapts to the lateness of its states)
};

struct Conn {
    Address addr;
    PeerId peer = kNoPeer;
    uint64_t id = 0; // the client's handshake nonce
    crypto::Key sendKey{}, recvKey{};
    uint64_t sendCounter = 1;            // 0 went with the handshake
    uint64_t recvHighest = 0, recvSeen = 1; // replay window: bit i = highest - i arrived
    float tokens = 0.0f;                 // incoming packet budget
    double tokenTime = 0.0;

    double lastRecv = 0.0, lastSend = -1e9;
    // Packet acks.
    uint16_t nextSeq = 1; // ack 0 with no bits means "nothing received yet"
    bool haveRemote = false;
    uint16_t remoteSeq = 0;
    uint32_t remoteBits = 0;
    struct Sent {
        bool used = false;
        uint16_t seq = 0;
        double time = 0.0;
        std::vector<uint16_t> reliable;
    };
    std::array<Sent, kSentHistory> sent;
    // Reliable messages out (until acknowledged) and in (until their turn).
    struct Out {
        uint16_t id = 0;
        Message msg;
        double lastSent = -1.0;
        bool acked = false;
    };
    uint16_t nextReliableOut = 0, nextReliableIn = 0;
    std::deque<Out> outbox;
    std::map<uint16_t, Message> inbox;
    std::vector<Message> unreliable;
    float rtt = 0.1f;
    bool rttValid = false;
    std::unordered_map<EntityId, uint32_t> sentStateSeq; // entity states already sent on this connection
};

struct Delayed {
    double at;
    Address to;
    std::vector<uint8_t> bytes;
};
} // namespace

struct NetSession::Impl {
    double now = 0.0;
    double clockOffset = 0.0; // client: host time - local time
    struct ClockSample { double offset; float rtt; };
    std::deque<ClockSample> clockSamples;
    double lastPing = -1e9, connectStarted = 0.0, lastRequest = -1e9, firstRequest = -1.0;
    Address hostAddr;
    // Handshake. Host: its key pair and the secret its tokens are made with. Client: its key pair,
    // nonce, and once the host answered, its token and the session keys.
    crypto::KeyPair keys;
    crypto::Key tokenSecret{}, passwordKey{};
    uint64_t nonce = 0;
    bool challenged = false;
    int responses = 0, passwordDenies = 0; // tries with this challenge; "wrong password" answers
    crypto::Key hostPub{}, token{}, c2h{}, h2c{};
    float handshakeTokens = 0.0f;
    double handshakeTokenTime = 0.0;
    std::vector<Conn> conns; // host: one per client; client: just the host
    std::vector<PeerId> remotePeers;
    std::map<EntityId, Entity> entities;
    uint16_t nextEntity = 1;
    std::deque<Delayed> delayed;
    std::mt19937_64 rng{std::random_device{}()};
    NetStats stats;
    std::vector<uint8_t> recvBuf = std::vector<uint8_t>(2048);

    Conn* conn(PeerId p) {
        for (Conn& c : conns)
            if (c.peer == p) return &c;
        return nullptr;
    }
    Conn* conn(const Address& a) {
        for (Conn& c : conns)
            if (c.addr == a) return &c;
        return nullptr;
    }
    float rand01() { return float(double(rng() >> 11) * (1.0 / 9007199254740992.0)); }
    Conn* conn(const Address& a, uint64_t id) {
        Conn* c = conn(a);
        return c && c->id == id ? c : nullptr;
    }

    // Sends a packet, through the simulated loss and delay if the settings ask for them.
    void rawSend(const NetSettings& st, UdpSocket& sock, const Address& to, std::vector<uint8_t> bytes) {
        stats.bytesSent += bytes.size();
        ++stats.packetsSent;
        if (st.packetTap) st.packetTap(to, bytes);
        if (st.simulatedLoss > 0.0f && rand01() < st.simulatedLoss) return;
        if (st.simulatedCorruption > 0.0f && rand01() < st.simulatedCorruption && !bytes.empty())
            bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
        if (st.simulatedDuplicate > 0.0f && rand01() < st.simulatedDuplicate)
            later(now + st.simulatedLatency + 0.05 + st.simulatedJitter * rand01(), to, bytes);
        if (st.simulatedLatency <= 0.0f && st.simulatedJitter <= 0.0f) {
            sock.send(to, bytes.data(), bytes.size());
            return;
        }
        later(now + st.simulatedLatency + st.simulatedJitter * rand01(), to, std::move(bytes));
    }
    void later(double at, const Address& to, std::vector<uint8_t> bytes) {
        // Sorted by delivery time (jitter may reorder packets, like a real network).
        auto it = std::upper_bound(delayed.begin(), delayed.end(), at, [](double t, const Delayed& d) { return t < d.at; });
        delayed.insert(it, Delayed{at, to, std::move(bytes)});
    }
};

// --- Helpers ---------------------------------------------------------------------------

static Message makeMessage(uint8_t kind, const ByteWriter& w) { return {kind, w.data}; }

// Token bucket: true if there is budget for one more (rate per second, burst = rate / 2 + 1).
static bool spend(float& tokens, double& last, double now, float rate) {
    tokens = std::min(rate * 0.5f + 1.0f, tokens + float(std::max(0.0, now - last)) * rate);
    last = now;
    if (tokens < 1.0f) return false;
    tokens -= 1.0f;
    return true;
}

static bool finite(const glm::vec3& v, float limit) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::abs(v.x) < limit &&
           std::abs(v.y) < limit && std::abs(v.z) < limit;
}

static std::span<const uint8_t> keySpan(const crypto::Key& k) { return {k.data(), k.size()}; }

// The two session keys (client to host, host to client) from the key exchange and the password.
static bool sessionKeys(const crypto::Key& priv, const crypto::Key& peerPub, const crypto::Key& clientPub,
                        const crypto::Key& hostPub, uint64_t nonce, uint32_t protocolId, const crypto::Key& passwordKey,
                        crypto::Key& c2h, crypto::Key& h2c) {
    crypto::Key shared;
    if (!crypto::x25519(priv, peerPub, shared)) return false;
    ByteWriter info;
    info.bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>("vxnet1 keys"), 11));
    info.u32(protocolId);
    info.bytes(keySpan(clientPub));
    info.bytes(keySpan(hostPub));
    info.u64(nonce);
    uint8_t out[64];
    crypto::hkdf(keySpan(shared), keySpan(passwordKey), info.data, out);
    std::memcpy(c2h.data(), out, 32);
    std::memcpy(h2c.data(), out + 32, 32);
    return true;
}

static std::vector<uint8_t> sealPacket(uint32_t protocolId, uint8_t type, uint64_t connId, const crypto::Key& key,
                                       uint64_t counter, std::span<const uint8_t> plain) {
    ByteWriter w;
    w.u32(protocolId);
    w.u8(type);
    w.u64(connId);
    w.u64(counter);
    std::vector<uint8_t> out = std::move(w.data);
    std::vector<uint8_t> aad(out);
    crypto::seal(key, counter, aad, plain, out);
    return out;
}

// Opens a sealed packet from c (header already read: type, id, counter), checking for replays.
static bool openPacket(Conn& c, std::span<const uint8_t> packet, uint64_t counter, std::vector<uint8_t>& plain) {
    if (counter + 64 <= c.recvHighest) return false; // too old to tell
    if (counter <= c.recvHighest && (c.recvSeen >> (c.recvHighest - counter)) & 1) return false; // seen
    if (!crypto::open(c.recvKey, counter, packet.first(kSealedHeader), packet.subspan(kSealedHeader), plain)) return false;
    if (counter > c.recvHighest) {
        const uint64_t d = counter - c.recvHighest;
        c.recvSeen = d >= 64 ? 1 : (c.recvSeen << d) | 1;
        c.recvHighest = counter;
    } else {
        c.recvSeen |= uint64_t(1) << (c.recvHighest - counter);
    }
    return true;
}

static void queue(Conn& c, Message msg, bool reliable) {
    if (reliable) c.outbox.push_back({c.nextReliableOut++, std::move(msg), -1.0, false});
    else c.unreliable.push_back(std::move(msg));
}

NetTransform interpolate(const NetTransform& a, double ta, const NetTransform& b, double tb, double t) {
    const double span = tb - ta;
    if (span <= 1e-6) return b;
    const float s = float(std::clamp((t - ta) / span, 0.0, 1.0));
    const float dt = float(span);
    const float s2 = s * s, s3 = s2 * s;
    const float h00 = 2 * s3 - 3 * s2 + 1, h10 = s3 - 2 * s2 + s, h01 = -2 * s3 + 3 * s2, h11 = s3 - s2;
    NetTransform r;
    r.position = h00 * a.position + h10 * dt * a.velocity + h01 * b.position + h11 * dt * b.velocity;
    r.velocity = glm::mix(a.velocity, b.velocity, s);
    r.rotation = glm::slerp(a.rotation, b.rotation, s);
    r.angularVelocity = glm::mix(a.angularVelocity, b.angularVelocity, s);
    return r;
}

static NetTransform extrapolate(const NetTransform& a, float dt) {
    NetTransform r = a;
    r.position += a.velocity * dt;
    const float w = glm::length(a.angularVelocity);
    if (w > 1e-5f) r.rotation = glm::normalize(glm::angleAxis(w * dt, a.angularVelocity / w) * a.rotation);
    return r;
}

static void writeState(ByteWriter& w, EntityId id, const Snap& s) {
    w.u32(id);
    w.f64(s.t);
    w.vec3(s.tr.position);
    w.quat(s.tr.rotation);
    w.vec3(s.tr.velocity);
    w.vec3(s.tr.angularVelocity);
    w.bytes(s.extra);
}

// --- Session -----------------------------------------------------------------------------

NetSession::NetSession(NetSettings s) : settings(s), m(std::make_unique<Impl>()) {}

NetSession::~NetSession() { disconnect(); }

bool NetSession::host(uint16_t port) {
    disconnect();
    m_failure = NetFailure::None;
    m->keys = crypto::generateKeyPair();
    m->passwordKey = crypto::passwordKey(settings.password, settings.protocolId);
    if (!crypto::randomBytes(m->tokenSecret.data(), m->tokenSecret.size())) {
        m_state = NetState::Failed;
        m_failure = NetFailure::Crypto;
        return false;
    }
    if (!m_socket.open(port)) {
        m_state = NetState::Failed;
        m_failure = NetFailure::Socket;
        return false;
    }
    m_state = NetState::Hosting;
    m_localPeer = kHostPeer;
    log::info("net: hosting on UDP port ", m_socket.localPort());
    return true;
}

bool NetSession::join(const Address& hostAddr) {
    disconnect();
    m_failure = NetFailure::None;
    m->keys = crypto::generateKeyPair();
    m->passwordKey = crypto::passwordKey(settings.password, settings.protocolId);
    m->challenged = false;
    m->passwordDenies = 0;
    m->clockSamples.clear();
    if (!crypto::randomBytes(&m->nonce, sizeof(m->nonce))) {
        m_state = NetState::Failed;
        m_failure = NetFailure::Crypto;
        return false;
    }
    m->nonce |= 1;
    if (!m_socket.open(0)) {
        m_state = NetState::Failed;
        m_failure = NetFailure::Socket;
        return false;
    }
    m_state = NetState::Connecting;
    m->hostAddr = hostAddr;
    m->connectStarted = -1.0; // set by the first update (its clock)
    m->lastRequest = -1e9;
    log::info("net: joining ", hostAddr.toString());
    return true;
}

void NetSession::disconnect() {
    if (m_state == NetState::Offline) return;
    for (Conn& c : m->conns)
        for (int i = 0; i < 3; ++i) { // no simulated loss: best effort
            const auto bytes = sealPacket(settings.protocolId, kDisconnect, c.id, c.sendKey, c.sendCounter++, {});
            m_socket.send(c.addr, bytes.data(), bytes.size());
        }
    const bool wasOnline = online();
    m->conns.clear();
    m->remotePeers.clear();
    m->delayed.clear();
    std::vector<EntityId> remote;
    for (auto& [id, e] : m->entities)
        if (e.owner != m_localPeer) remote.push_back(id);
    for (EntityId id : remote) {
        m->entities.erase(id);
        if (onEntityDespawned) onEntityDespawned(id);
    }
    m->entities.clear();
    m_socket.close();
    m_state = NetState::Offline;
    m_localPeer = kNoPeer;
    if (wasOnline && onDisconnected) onDisconnected();
}

std::vector<PeerId> NetSession::peers() const { return m->remotePeers; }

double NetSession::time() const { return m_state == NetState::Hosting ? m->now : m->now + m->clockOffset; }

NetStats NetSession::stats() const {
    NetStats s = m->stats;
    s.peers = int(m->remotePeers.size());
    s.entities = int(m->entities.size());
    float rtt = 0.0f;
    int n = 0;
    for (const Conn& c : m->conns) {
        rtt += c.rtt;
        ++n;
        for (const auto& o : c.outbox) s.reliablePending += o.acked ? 0 : 1;
    }
    s.rttMs = n ? rtt / float(n) * 1000.0f : 0.0f;
    return s;
}

// --- Sending ---------------------------------------------------------------------------

void NetSession::send(PeerId to, uint8_t type, std::span<const uint8_t> data, bool reliable) {
    if (!online()) return;
    ByteWriter w;
    w.u16(m_localPeer);
    w.u16(to);
    w.u8(type);
    w.bytes(data);
    const Message msg = makeMessage(kGame, w);
    if (isHost()) {
        for (Conn& c : m->conns)
            if (to == kAllPeers || c.peer == to) queue(c, msg, reliable);
    } else if (!m->conns.empty() && to != m_localPeer) {
        queue(m->conns[0], msg, reliable); // the host delivers or relays it
    }
}

EntityId NetSession::spawnEntity(uint16_t kind, std::span<const uint8_t> spawnData) {
    if (!online()) return 0;
    const EntityId id = (EntityId(m_localPeer) << 16) | m->nextEntity++;
    if (m->nextEntity == 0) m->nextEntity = 1;
    Entity& e = m->entities[id];
    e.owner = m_localPeer;
    e.kind = kind;
    e.spawnData.assign(spawnData.begin(), spawnData.end());
    ByteWriter w;
    w.u32(id);
    w.u16(kind);
    w.bytes(spawnData);
    for (Conn& c : m->conns) queue(c, makeMessage(kSpawn, w), true);
    return id;
}

void NetSession::despawnEntity(EntityId id) {
    auto it = m->entities.find(id);
    if (it == m->entities.end() || it->second.owner != m_localPeer) return;
    m->entities.erase(it);
    ByteWriter w;
    w.u32(id);
    for (Conn& c : m->conns) queue(c, makeMessage(kDespawn, w), true);
}

void NetSession::setEntityState(EntityId id, const NetTransform& t, std::span<const uint8_t> extra, double at) {
    auto it = m->entities.find(id);
    if (it == m->entities.end() || it->second.owner != m_localPeer) return;
    Entity& e = it->second;
    const double now = time();
    // (A given time is kept within a moment of now, and never before the last state's.)
    e.latest.t = at < 0.0 ? now : std::max(std::clamp(at, now - 0.25, now), e.latest.t + 1e-6);
    e.latest.tr = t;
    e.latest.extra.assign(extra.begin(), extra.end());
    ++e.stateSeq;
}

float NetSession::entityDelay(EntityId id) const {
    auto it = m->entities.find(id);
    return it == m->entities.end() || it->second.delay < 0.0f ? settings.interpolationDelay : it->second.delay;
}

bool NetSession::sampleEntity(EntityId id, NetTransform& out, std::vector<uint8_t>* extra) const {
    return sampleEntity(id, time() - entityDelay(id), out, extra);
}

bool NetSession::sampleEntity(EntityId id, double t, NetTransform& out, std::vector<uint8_t>* extra) const {
    auto it = m->entities.find(id);
    if (it == m->entities.end()) return false;
    const Entity& e = it->second;
    if (e.owner == m_localPeer) {
        if (e.stateSeq == 0) return false;
        out = e.latest.tr;
        if (extra) *extra = e.latest.extra;
        return true;
    }
    const auto& b = e.buffer;
    if (b.empty()) return false;
    if (t <= b.front().t) {
        out = b.front().tr;
        if (extra) *extra = b.front().extra;
        return true;
    }
    for (size_t i = 0; i + 1 < b.size(); ++i)
        if (t < b[i + 1].t) {
            out = interpolate(b[i].tr, b[i].t, b[i + 1].tr, b[i + 1].t, t);
            if (extra) *extra = b[i].extra;
            return true;
        }
    out = extrapolate(b.back().tr, float(std::min(t - b.back().t, double(settings.maxExtrapolation))));
    if (extra) *extra = b.back().extra;
    return true;
}

// --- Receiving -------------------------------------------------------------------------

namespace {
void pushSnap(Entity& e, Snap s) {
    auto& b = e.buffer;
    if (!b.empty() && s.t <= b.front().t - 1.0) return; // ancient
    auto it = std::upper_bound(b.begin(), b.end(), s.t, [](double t, const Snap& x) { return t < x.t; });
    if (it != b.begin() && std::prev(it)->t == s.t) return; // duplicate
    b.insert(it, std::move(s));
    while (b.size() > 64 || (b.size() > 2 && b.back().t - b.front().t > 2.0)) b.pop_front();
}
} // namespace

// --- Handshake -------------------------------------------------------------------------

// The token the host gives a newcomer: proves, when it comes back, that they got it at that address
// (so it isn't faked) recently. Made from a secret, so the host keeps no state until it is used.
static crypto::Key handshakeToken(const crypto::Key& secret, const Address& from, uint64_t nonce,
                                  const crypto::Key& clientPub, uint64_t period) {
    ByteWriter w;
    w.u32(from.ip);
    w.u16(from.port);
    w.u64(nonce);
    w.bytes(keySpan(clientPub));
    w.u64(period);
    return crypto::hmacSha256(keySpan(secret), w.data);
}

void NetSession::sendHandshake() {
    Impl& I = *m;
    ByteWriter w;
    w.u32(settings.protocolId);
    if (!I.challenged) {
        w.u8(kConnectRequest);
        w.u8(kVersion);
        w.u64(I.nonce);
        w.bytes(keySpan(I.keys.pub));
        w.data.resize(kHandshakeSize, 0);
        I.rawSend(settings, m_socket, I.hostAddr, std::move(w.data));
        return;
    }
    // No answer to several responses (the token may have been damaged on the way): a new challenge.
    if (++I.responses > 6) {
        I.challenged = false;
        sendHandshake();
        return;
    }
    w.u8(kConnectResponse);
    w.u64(I.nonce);
    w.bytes(keySpan(I.keys.pub));
    w.bytes(keySpan(I.token));
    w.u64(0); // counter
    std::vector<uint8_t> out = w.data;
    crypto::seal(I.c2h, 0, w.data, std::span<const uint8_t>(kJoinProof, sizeof(kJoinProof)), out);
    I.rawSend(settings, m_socket, I.hostAddr, std::move(out));
}

bool NetSession::clientHandshake(uint8_t type, std::span<const uint8_t> packet) {
    Impl& I = *m;
    ByteReader r(packet);
    r.u32();
    r.u8();
    if (type == kChallenge) {
        if (r.u64() != I.nonce || I.challenged) return false;
        auto hostPub = r.bytes(32), token = r.bytes(32);
        if (!r.ok()) return false;
        std::memcpy(I.hostPub.data(), hostPub.data(), 32);
        std::memcpy(I.token.data(), token.data(), 32);
        if (!sessionKeys(I.keys.priv, I.hostPub, I.keys.pub, I.hostPub, I.nonce, settings.protocolId, I.passwordKey, I.c2h, I.h2c))
            return false;
        I.challenged = true;
        I.responses = 0;
        I.lastRequest = I.now;
        sendHandshake(); // the response, at once
        return true;
    }
    if (type == kConnectDeny) {
        if (r.u64() != I.nonce) return false;
        const uint8_t reason = r.u8();
        if (!r.ok()) return false;
        // A damaged challenge or response looks like a wrong password to the host: start over
        // (with a new challenge) a couple of times before believing it.
        if (reason == kDenyPassword && I.challenged && ++I.passwordDenies < 3) {
            I.challenged = false;
            I.lastRequest = -1e9;
            return true;
        }
        m_failure = reason == kDenyPassword ? NetFailure::WrongPassword : NetFailure::Full;
        log::warn("net: the host said no (", reason == kDenyPassword ? "wrong password" : "full", ")");
        m_state = NetState::Failed;
        m_socket.close();
        return true;
    }
    if (type != kConnectAccept || !I.challenged) return false;
    const uint64_t nonce = r.u64(), counter = r.u64();
    if (nonce != I.nonce || !r.ok() || counter > (uint64_t(1) << 40)) return false;
    std::vector<uint8_t> plain;
    if (!crypto::open(I.h2c, counter, packet.first(kSealedHeader), packet.subspan(kSealedHeader), plain)) return false;
    ByteReader a(plain);
    const PeerId id = a.u16();
    const double hostTime = a.f64();
    if (!a.ok() || !std::isfinite(hostTime) || id == kHostPeer || id >= kNoPeer) return false;
    Conn c;
    c.addr = I.hostAddr;
    c.peer = kHostPeer;
    c.id = I.nonce;
    c.sendKey = I.c2h;
    c.recvKey = I.h2c;
    c.recvHighest = counter; // this accept's counter is used
    c.lastRecv = I.now;
    c.tokenTime = I.now;
    const float rtt = float(I.now - I.lastRequest);
    c.rtt = std::clamp(rtt, 0.001f, 1.0f);
    I.clockOffset = hostTime + c.rtt * 0.5 - I.now;
    I.conns.push_back(std::move(c));
    I.remotePeers = {kHostPeer};
    m_localPeer = id;
    m_state = NetState::Connected;
    log::info("net: joined as peer ", id);
    if (onConnected) onConnected();
    if (onPeerJoined) onPeerJoined(kHostPeer);
    return true;
}

bool NetSession::hostHandshake(const Address& from, uint8_t type, std::span<const uint8_t> packet) {
    Impl& I = *m;
    ByteReader r(packet);
    r.u32();
    r.u8();
    const uint64_t period = uint64_t(std::max(0.0, I.now) / kTokenPeriod);
    if (type == kConnectRequest) {
        // Cheap to answer (an HMAC), and the answer is smaller than the request; still rate limited.
        if (packet.size() < kHandshakeSize) return false;
        const uint8_t version = r.u8();
        const uint64_t nonce = r.u64();
        auto pub = r.bytes(32);
        if (!r.ok() || version != kVersion) return false;
        if (!spend(I.handshakeTokens, I.handshakeTokenTime, I.now, settings.maxHandshakesPerSecond * 10.0f)) return false;
        crypto::Key clientPub;
        std::memcpy(clientPub.data(), pub.data(), 32);
        ByteWriter w;
        w.u32(settings.protocolId);
        w.u8(kChallenge);
        w.u64(nonce);
        w.bytes(keySpan(I.keys.pub));
        w.bytes(keySpan(handshakeToken(I.tokenSecret, from, nonce, clientPub, period)));
        I.rawSend(settings, m_socket, from, std::move(w.data));
        return true;
    }
    // ConnectResponse.
    const uint64_t nonce = r.u64();
    auto pub = r.bytes(32), token = r.bytes(32);
    const uint64_t counter = r.u64();
    if (!r.ok() || counter != 0) return false;
    // The accept: the client's id and the clock now. A new counter each time, so it's sealed anew.
    auto sendAccept = [&](Conn& c) {
        ByteWriter h;
        h.u32(settings.protocolId);
        h.u8(kConnectAccept);
        h.u64(c.id);
        const uint64_t counter = c.sendCounter++;
        h.u64(counter);
        ByteWriter a;
        a.u16(c.peer);
        a.f64(I.now);
        std::vector<uint8_t> out = h.data;
        crypto::seal(c.sendKey, counter, h.data, a.data, out);
        I.rawSend(settings, m_socket, from, std::move(out));
    };
    if (Conn* c = I.conn(from)) { // already in (the accept was lost), or someone else at that address
        if (c->id != nonce || !spend(c->tokens, c->tokenTime, I.now, settings.maxPacketsPerSecond)) return false;
        sendAccept(*c);
        return true;
    }
    crypto::Key clientPub;
    std::memcpy(clientPub.data(), pub.data(), 32);
    const crypto::Key now0 = handshakeToken(I.tokenSecret, from, nonce, clientPub, period);
    const crypto::Key prev = handshakeToken(I.tokenSecret, from, nonce, clientPub, period - 1);
    if (!crypto::equal(token.data(), now0.data(), 32) && !(period > 0 && crypto::equal(token.data(), prev.data(), 32)))
        return false;
    // The key exchange costs more: limited.
    if (!spend(I.handshakeTokens, I.handshakeTokenTime, I.now, settings.maxHandshakesPerSecond)) return false;
    auto deny = [&](uint8_t reason) {
        ByteWriter w;
        w.u32(settings.protocolId);
        w.u8(kConnectDeny);
        w.u64(nonce);
        w.u8(reason);
        I.rawSend(settings, m_socket, from, std::move(w.data));
    };
    crypto::Key c2h, h2c;
    if (!sessionKeys(I.keys.priv, clientPub, clientPub, I.keys.pub, nonce, settings.protocolId, I.passwordKey, c2h, h2c))
        return false;
    std::vector<uint8_t> proof;
    if (!crypto::open(c2h, 0, packet.first(4 + 1 + 8 + 32 + 32 + 8), packet.subspan(4 + 1 + 8 + 32 + 32 + 8), proof) ||
        !crypto::equal(proof.data(), kJoinProof, std::min(proof.size(), sizeof(kJoinProof))) || proof.size() != sizeof(kJoinProof)) {
        deny(kDenyPassword); // the keys differ: another password (or none)
        log::info("net: ", from.toString(), " gave the wrong password");
        return true;
    }
    if (int(I.conns.size()) + 1 >= settings.maxPeers) {
        deny(kDenyFull);
        return true;
    }
    PeerId id = 1;
    while (I.conn(id)) ++id;
    Conn c;
    c.addr = from;
    c.peer = id;
    c.id = nonce;
    c.sendKey = h2c;
    c.recvKey = c2h;
    c.sendCounter = 0;
    c.recvHighest = 0; // counter 0 (the response) is used
    c.lastRecv = I.now;
    c.tokenTime = I.now;
    // The newcomer learns who's here and what exists; the others learn about it.
    for (PeerId p : I.remotePeers) {
        ByteWriter w;
        w.u16(p);
        w.u8(1);
        queue(c, makeMessage(kPeer, w), true);
    }
    for (auto& [eid, e] : I.entities) {
        ByteWriter w;
        w.u32(eid);
        w.u16(e.kind);
        w.bytes(e.spawnData);
        queue(c, makeMessage(kSpawn, w), true);
    }
    ByteWriter joined;
    joined.u16(id);
    joined.u8(1);
    for (Conn& o : I.conns) queue(o, makeMessage(kPeer, joined), true);
    sendAccept(c);
    I.conns.push_back(std::move(c));
    I.remotePeers.push_back(id);
    log::info("net: peer ", id, " joined from ", from.toString());
    if (onPeerJoined) onPeerJoined(id);
    return true;
}

void NetSession::update(double now) {
    Impl& I = *m;
    I.now = now;
    // Simulated delay line.
    while (!I.delayed.empty() && I.delayed.front().at <= now) {
        m_socket.send(I.delayed.front().to, I.delayed.front().bytes.data(), I.delayed.front().bytes.size());
        I.delayed.pop_front();
    }
    if (!m_socket.isOpen()) return;


    // Removes a client (host side): its entities go, everyone is told.
    auto dropClient = [&](size_t index, const char* why) {
        const PeerId peer = I.conns[index].peer;
        log::info("net: peer ", peer, " left (", why, ")");
        I.conns.erase(I.conns.begin() + long(index));
        I.remotePeers.erase(std::remove(I.remotePeers.begin(), I.remotePeers.end(), peer), I.remotePeers.end());
        std::vector<EntityId> gone;
        for (auto& [id, e] : I.entities)
            if (e.owner == peer) gone.push_back(id);
        for (EntityId id : gone) {
            I.entities.erase(id);
            if (onEntityDespawned) onEntityDespawned(id);
            ByteWriter w;
            w.u32(id);
            for (Conn& c : I.conns) queue(c, makeMessage(kDespawn, w), true);
        }
        ByteWriter w;
        w.u16(peer);
        w.u8(0);
        for (Conn& c : I.conns) queue(c, makeMessage(kPeer, w), true);
        if (onPeerLeft) onPeerLeft(peer);
    };
    auto lostHost = [&](const char* why) {
        log::info("net: disconnected from the host (", why, ")");
        const bool wasConnected = m_state == NetState::Connected;
        std::vector<EntityId> gone;
        for (auto& [id, e] : I.entities)
            if (e.owner != m_localPeer) gone.push_back(id);
        for (EntityId id : gone) {
            I.entities.erase(id);
            if (onEntityDespawned) onEntityDespawned(id);
        }
        I.entities.clear();
        I.conns.clear();
        I.remotePeers.clear();
        m_socket.close();
        m_state = wasConnected ? NetState::Offline : NetState::Failed;
        m_localPeer = kNoPeer;
        if (wasConnected && onDisconnected) onDisconnected();
    };

    // Handles one message from connection c. Host relays what's meant for others.
    auto handle = [&](Conn& c, const Message& msg, bool reliable) {
        ByteReader r(msg.payload);
        switch (msg.kind) {
        case kGame: {
            const PeerId origin = r.u16();
            const PeerId to = r.u16();
            const uint8_t type = r.u8();
            if (isHost()) {
                if (origin != c.peer) return; // clients speak for themselves
                if (to != kHostPeer && to != m_localPeer)
                    for (Conn& o : I.conns)
                        if (o.peer != c.peer && (to == kAllPeers || to == o.peer)) queue(o, msg, reliable);
                if (to != kHostPeer && to != kAllPeers) return; // only for that peer
            }
            ByteReader data(r.rest());
            if (onMessage) onMessage(origin, type, data);
            break;
        }
        case kSpawn: {
            const EntityId id = r.u32();
            const uint16_t kind = r.u16();
            const PeerId owner = ownerOf(id);
            if (isHost() && owner != c.peer) return;
            if (owner == m_localPeer || I.entities.count(id)) return;
            if (isHost()) { // a peer can't fill the host's memory with entities
                int owned = 0;
                for (const auto& [eid, e] : I.entities) owned += e.owner == owner ? 1 : 0;
                if (owned >= settings.maxEntitiesPerPeer) return;
            }
            Entity& e = I.entities[id];
            e.owner = owner;
            e.kind = kind;
            auto rest = r.rest();
            e.spawnData.assign(rest.begin(), rest.end());
            if (isHost())
                for (Conn& o : I.conns)
                    if (o.peer != c.peer) queue(o, msg, true);
            ByteReader data(e.spawnData);
            if (onEntitySpawned) onEntitySpawned(id, owner, kind, data);
            break;
        }
        case kDespawn: {
            const EntityId id = r.u32();
            auto it = I.entities.find(id);
            if (it == I.entities.end() || it->second.owner == m_localPeer) return;
            if (isHost() && it->second.owner != c.peer) return;
            I.entities.erase(it);
            if (isHost())
                for (Conn& o : I.conns)
                    if (o.peer != c.peer) queue(o, msg, true);
            if (onEntityDespawned) onEntityDespawned(id);
            break;
        }
        case kState: {
            const EntityId id = r.u32();
            auto it = I.entities.find(id);
            if (it == I.entities.end() || it->second.owner == m_localPeer) return;
            if (isHost() && it->second.owner != c.peer) return;
            Snap s;
            s.t = r.f64();
            s.tr.position = r.vec3();
            s.tr.rotation = r.quat();
            s.tr.velocity = r.vec3();
            s.tr.angularVelocity = r.vec3();
            auto rest = r.rest();
            s.extra.assign(rest.begin(), rest.end());
            // Nonsense (NaN, absurd values, far off the clock) is dropped, not passed on.
            if (!r.ok() || !std::isfinite(s.t) || std::abs(s.t - time()) > 10.0 || !finite(s.tr.position, 1e7f) ||
                !finite(s.tr.velocity, 1e5f) || !finite(s.tr.angularVelocity, 1e4f))
                return;
            Entity& e = it->second;
            if (s.t > e.latest.t) { // newest: what the host relays
                e.latest = s;
                ++e.stateSeq;
                if (onEntityState) onEntityState(id, e.owner, s.t, s.tr);
            }
            // Adaptive delay: enough that the next state has usually arrived by the time it's
            // needed (its age on arrival plus a send interval), rising at once, easing back down.
            const float age = float(time() - s.t);
            const float want = std::clamp(age + 1.5f / std::max(settings.sendRate, 1.0f), settings.interpolationDelay, 0.6f);
            e.delay = e.delay < 0.0f || want > e.delay ? want : e.delay + (want - e.delay) * 0.01f;
            pushSnap(e, std::move(s));
            break;
        }
        case kPing: {
            if (!isHost()) return;
            ByteWriter w;
            w.f64(r.f64());
            w.f64(I.now);
            queue(c, makeMessage(kPong, w), false);
            c.lastSend = -1e9; // answer in this update: time held back would skew the clock estimate
            break;
        }
        case kPong: {
            if (isHost()) return;
            const double sent = r.f64(), hostTime = r.f64();
            const float rtt = float(I.now - sent);
            if (!r.ok() || !std::isfinite(hostTime) || !(rtt >= 0.0f && rtt <= 5.0f)) return;
            c.rtt = c.rttValid ? c.rtt * 0.9f + rtt * 0.1f : rtt;
            c.rttValid = true;
            // The offset from the sample with the shortest round trip of the last few is the best.
            I.clockSamples.push_back({hostTime + rtt * 0.5 - I.now, rtt});
            if (I.clockSamples.size() > 16) I.clockSamples.pop_front();
            const auto best = std::min_element(I.clockSamples.begin(), I.clockSamples.end(),
                                               [](const auto& a, const auto& b) { return a.rtt < b.rtt; });
            // The first right away (the join's estimate is rough: its answer may be to an earlier
            // try); then ease toward it, so the shared clock never jumps (remote motion would hitch).
            if (I.clockSamples.size() == 1) I.clockOffset = best->offset;
            else I.clockOffset += (best->offset - I.clockOffset) * 0.2;
            break;
        }
        case kPeer: {
            if (isHost()) return;
            const PeerId p = r.u16();
            const bool joined = r.u8() != 0;
            auto it = std::find(I.remotePeers.begin(), I.remotePeers.end(), p);
            if (joined && it == I.remotePeers.end() && p != m_localPeer) {
                I.remotePeers.push_back(p);
                if (onPeerJoined) onPeerJoined(p);
            } else if (!joined && it != I.remotePeers.end()) {
                I.remotePeers.erase(it);
                if (onPeerLeft) onPeerLeft(p);
            }
            break;
        }
        default: break;
        }
    };

    // Receive everything waiting.
    std::vector<uint8_t> plain;
    for (;;) {
        Address from;
        const int n = m_socket.receive(from, I.recvBuf.data(), I.recvBuf.size());
        if (n < 0) break;
        I.stats.bytesReceived += uint64_t(n);
        ++I.stats.packetsReceived;
        const std::span<const uint8_t> packet(I.recvBuf.data(), size_t(n));
        ByteReader r(packet);
        const uint32_t proto = r.u32();
        const uint8_t type = r.u8();
        if (!r.ok() || proto != settings.protocolId) {
            ++I.stats.packetsRejected;
            continue;
        }

        if (isHost() && (type == kConnectRequest || type == kConnectResponse)) {
            if (!hostHandshake(from, type, packet)) ++I.stats.packetsRejected;
            continue;
        }
        if (m_state == NetState::Connecting) {
            if (from != I.hostAddr || !clientHandshake(type, packet)) ++I.stats.packetsRejected;
            continue;
        }
        if (type != kData && type != kDisconnect) {
            ++I.stats.packetsRejected;
            continue;
        }

        // Sealed: from a connection we know, within its rate, decrypts, not a replay.
        const uint64_t connId = r.u64(), counter = r.u64();
        Conn* c = r.ok() ? I.conn(from, connId) : nullptr;
        if (!c || !spend(c->tokens, c->tokenTime, now, settings.maxPacketsPerSecond) || !openPacket(*c, packet, counter, plain)) {
            ++I.stats.packetsRejected;
            continue;
        }
        if (type == kDisconnect) {
            if (isHost()) dropClient(size_t(c - I.conns.data()), "left");
            else lostHost("the host left");
            if (!m_socket.isOpen()) return;
            continue;
        }
        r = ByteReader(plain);
        const uint16_t seq = r.u16(), ack = r.u16();
        const uint32_t ackBits = r.u32();
        if (!r.ok()) continue;

        // Duplicate packet? Otherwise note it for our acks.
        if (c->haveRemote) {
            if (seq == c->remoteSeq) continue;
            if (seqNewer(seq, c->remoteSeq)) {
                const uint16_t d = uint16_t(seq - c->remoteSeq);
                c->remoteBits = d >= 32 ? 0u : ((c->remoteBits << d) | (1u << (d - 1)));
                c->remoteSeq = seq;
            } else {
                const uint16_t d = uint16_t(c->remoteSeq - seq);
                if (d > 32 || (c->remoteBits & (1u << (d - 1)))) continue;
                c->remoteBits |= 1u << (d - 1);
            }
        } else {
            c->haveRemote = true;
            c->remoteSeq = seq;
            c->remoteBits = 0;
        }
        c->lastRecv = now;

        // Their acks: packets of ours that arrived, with the reliable messages in them.
        for (int i = -1; i < 32 && (ack != 0 || ackBits != 0); ++i) {
            if (i >= 0 && !(ackBits & (1u << i))) continue;
            const uint16_t s = uint16_t(ack - uint16_t(i + 1));
            Conn::Sent& p = c->sent[s % kSentHistory];
            if (!p.used || p.seq != s) continue;
            p.used = false;
            for (uint16_t rid : p.reliable)
                for (auto& o : c->outbox)
                    if (o.id == rid) o.acked = true;
            if (isHost()) { // clients measure with pings (they also need the clock)
                const float rtt = float(now - p.time);
                c->rtt = c->rttValid ? c->rtt * 0.9f + rtt * 0.1f : rtt;
                c->rttValid = true;
            }
        }
        while (!c->outbox.empty() && c->outbox.front().acked) c->outbox.pop_front();

        // Messages. Reliable ones are delivered in order.
        const PeerId peer = c->peer;
        while (r.remaining() > 0) {
            const uint8_t head = r.u8();
            uint16_t rid = 0;
            if (head & kReliableBit) rid = r.u16();
            const uint16_t len = r.u16();
            auto body = r.bytes(len);
            if (!r.ok()) break;
            Message msg{uint8_t(head & ~kReliableBit), std::vector<uint8_t>(body.begin(), body.end())};
            if (!(head & kReliableBit)) {
                handle(*c, msg, false);
            } else if (rid == c->nextReliableIn) {
                handle(*c, msg, true);
                c = I.conn(peer);
                if (!c) break;
                ++c->nextReliableIn;
                for (auto it = c->inbox.find(c->nextReliableIn); it != c->inbox.end(); it = c->inbox.find(c->nextReliableIn)) {
                    Message next = std::move(it->second);
                    c->inbox.erase(it);
                    handle(*c, next, true);
                    c = I.conn(peer);
                    if (!c) break;
                    ++c->nextReliableIn;
                }
                if (!c) break;
            } else if (seqNewer(rid, c->nextReliableIn)) {
                // Ahead of the next one: kept until its turn, within the limit.
                if (int(uint16_t(rid - c->nextReliableIn)) >= settings.maxPendingReliable ||
                    int(c->inbox.size()) >= settings.maxPendingReliable) {
                    if (isHost()) dropClient(size_t(c - I.conns.data()), "too many messages");
                    else lostHost("too many messages");
                    break;
                }
                c->inbox.emplace(rid, std::move(msg));
            } // else: already delivered
            c = I.conn(peer);
            if (!c) break;
        }
        if (!m_socket.isOpen()) return;
    }

    // Connecting: ask until answered.
    if (m_state == NetState::Connecting) {
        if (I.connectStarted < 0.0) I.connectStarted = now;
        if (now - I.connectStarted > settings.connectTimeout) {
            log::warn("net: no answer from ", I.hostAddr.toString());
            m_state = NetState::Failed;
            m_failure = NetFailure::NoAnswer;
            m_socket.close();
            return;
        }
        if (now - I.lastRequest > 0.25) {
            I.lastRequest = now;
            if (I.firstRequest < 0.0) I.firstRequest = now;
            sendHandshake();
        }
        return;
    }

    // Timeouts, and peers that don't take what we send (their queue would grow without end).
    for (size_t i = I.conns.size(); i-- > 0;)
        if (now - I.conns[i].lastRecv > settings.timeout || int(I.conns[i].outbox.size()) > settings.maxPendingReliable) {
            const char* why = now - I.conns[i].lastRecv > settings.timeout ? "timed out" : "not keeping up";
            if (isHost()) dropClient(i, why);
            else {
                lostHost(why);
                return;
            }
        }

    // Clock pings (client).
    if (m_state == NetState::Connected && now - I.lastPing > 0.5 && !I.conns.empty()) {
        I.lastPing = now;
        ByteWriter w;
        w.f64(now);
        queue(I.conns[0], makeMessage(kPing, w), false);
        I.conns[0].lastSend = -1e9; // now, for the same reason
    }

    // Packets, at the send rate.
    const double interval = 1.0 / std::max(settings.sendRate, 1.0f);
    for (Conn& c : I.conns) {
        // On a steady schedule (a 60 Hz caller gets 30 sends a second, not every third frame).
        if (now - c.lastSend < interval - 1e-4) continue;
        c.lastSend = now - c.lastSend > 2.0 * interval ? now : c.lastSend + interval;
        // Entity states this connection hasn't had: ours, and (host) everyone else's but its own.
        for (auto& [id, e] : I.entities) {
            if (e.stateSeq == 0 || e.owner == c.peer) continue;
            if (e.owner != m_localPeer && !isHost()) continue;
            uint32_t& sentSeq = c.sentStateSeq[id];
            if (sentSeq == e.stateSeq) continue;
            sentSeq = e.stateSeq;
            ByteWriter w;
            writeState(w, id, e.latest);
            c.unreliable.push_back(makeMessage(kState, w));
        }

        const float resend = std::max(0.05f, c.rtt * 1.5f);
        size_t nextUnreliable = 0;
        for (int packet = 0; packet < 4; ++packet) {
            ByteWriter w; // the plaintext, sealed at the end
            const uint16_t seq = c.nextSeq++;
            w.u16(seq);
            w.u16(c.remoteSeq);
            w.u32(c.remoteBits);
            Conn::Sent& rec = c.sent[seq % kSentHistory];
            rec = {};
            rec.used = true;
            rec.seq = seq;
            rec.time = now;
            bool more = false;
            for (auto& o : c.outbox) {
                if (o.acked || (o.lastSent >= 0.0 && now - o.lastSent < resend)) continue;
                if (w.size() + 5 + o.msg.payload.size() > kMaxPlain) { more = true; break; }
                w.u8(o.msg.kind | kReliableBit);
                w.u16(o.id);
                w.u16(uint16_t(o.msg.payload.size()));
                w.bytes(o.msg.payload);
                o.lastSent = now;
                rec.reliable.push_back(o.id);
            }
            for (; nextUnreliable < c.unreliable.size(); ++nextUnreliable) {
                const Message& u = c.unreliable[nextUnreliable];
                if (w.size() + 3 + u.payload.size() > kMaxPlain) { more = true; break; }
                w.u8(u.kind);
                w.u16(uint16_t(u.payload.size()));
                w.bytes(u.payload);
            }
            I.rawSend(settings, m_socket, c.addr, sealPacket(settings.protocolId, kData, c.id, c.sendKey, c.sendCounter++, w.data));
            if (!more) break;
        }
        c.unreliable.clear(); // what didn't fit is stale by the next packet
    }
}

} // namespace voxel::net
