#include "voxel/net/NetSession.h"
#include "voxel/core/Log.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <map>
#include <random>
#include <unordered_map>

namespace voxel::net {

namespace {
// Packet types.
enum : uint8_t { kConnectRequest = 1, kConnectAccept = 2, kConnectDeny = 3, kData = 4, kDisconnect = 5 };
// Message kinds inside data packets (low 7 bits; bit 7 = reliable, followed by a u16 reliable id).
enum : uint8_t { kGame = 1, kSpawn = 2, kDespawn = 3, kState = 4, kPing = 5, kPong = 6, kPeer = 7 };
constexpr uint8_t kReliableBit = 0x80;
constexpr size_t kMaxPacket = 1200; // stays under typical MTUs, no IP fragmentation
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
    uint64_t salt = 0;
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
    double lastPing = -1e9, connectStarted = 0.0, lastRequest = -1e9;
    Address hostAddr;
    uint64_t salt = 0;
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

    // Sends a packet, through the simulated loss and delay if the settings ask for them.
    void rawSend(const NetSettings& st, UdpSocket& sock, const Address& to, std::vector<uint8_t> bytes) {
        stats.bytesSent += bytes.size();
        ++stats.packetsSent;
        if (st.simulatedLoss > 0.0f && rand01() < st.simulatedLoss) return;
        if (st.simulatedLatency <= 0.0f && st.simulatedJitter <= 0.0f) {
            sock.send(to, bytes.data(), bytes.size());
            return;
        }
        const double at = now + st.simulatedLatency + st.simulatedJitter * rand01();
        // Sorted by delivery time (jitter may reorder packets, like a real network).
        auto it = std::upper_bound(delayed.begin(), delayed.end(), at, [](double t, const Delayed& d) { return t < d.at; });
        delayed.insert(it, Delayed{at, to, std::move(bytes)});
    }
};

// --- Helpers ---------------------------------------------------------------------------

static Message makeMessage(uint8_t kind, const ByteWriter& w) { return {kind, w.data}; }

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
    if (!m_socket.open(port)) {
        m_state = NetState::Failed;
        return false;
    }
    m_state = NetState::Hosting;
    m_localPeer = kHostPeer;
    log::info("net: hosting on UDP port ", m_socket.localPort());
    return true;
}

bool NetSession::join(const Address& hostAddr) {
    disconnect();
    if (!m_socket.open(0)) {
        m_state = NetState::Failed;
        return false;
    }
    m_state = NetState::Connecting;
    m->hostAddr = hostAddr;
    m->salt = m->rng() | 1;
    m->connectStarted = -1.0; // set by the first update (its clock)
    m->lastRequest = -1e9;
    log::info("net: joining ", hostAddr.toString());
    return true;
}

void NetSession::disconnect() {
    if (m_state == NetState::Offline) return;
    for (Conn& c : m->conns) {
        ByteWriter w;
        w.u32(settings.protocolId);
        w.u8(kDisconnect);
        w.u64(c.salt);
        for (int i = 0; i < 3; ++i) m_socket.send(c.addr, w.data.data(), w.size()); // no simulated loss: best effort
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

void NetSession::setEntityState(EntityId id, const NetTransform& t, std::span<const uint8_t> extra) {
    auto it = m->entities.find(id);
    if (it == m->entities.end() || it->second.owner != m_localPeer) return;
    Entity& e = it->second;
    e.latest.t = time();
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

void NetSession::update(double now) {
    Impl& I = *m;
    I.now = now;
    // Simulated delay line.
    while (!I.delayed.empty() && I.delayed.front().at <= now) {
        m_socket.send(I.delayed.front().to, I.delayed.front().bytes.data(), I.delayed.front().bytes.size());
        I.delayed.pop_front();
    }
    if (!m_socket.isOpen()) return;

    auto sendControl = [&](const Address& to, uint8_t type, uint64_t salt, auto&& extra) {
        ByteWriter w;
        w.u32(settings.protocolId);
        w.u8(type);
        w.u64(salt);
        extra(w);
        I.rawSend(settings, m_socket, to, std::move(w.data));
    };
    auto noExtra = [](ByteWriter&) {};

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
            if (!r.ok()) return;
            Entity& e = it->second;
            if (s.t > e.latest.t) { // newest: what the host relays
                e.latest = s;
                ++e.stateSeq;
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
            if (rtt < 0.0f || rtt > 5.0f) return;
            c.rtt = c.rttValid ? c.rtt * 0.9f + rtt * 0.1f : rtt;
            c.rttValid = true;
            // The offset from the sample with the shortest round trip of the last few is the best.
            I.clockSamples.push_back({hostTime + rtt * 0.5 - I.now, rtt});
            if (I.clockSamples.size() > 16) I.clockSamples.pop_front();
            const auto best = std::min_element(I.clockSamples.begin(), I.clockSamples.end(),
                                               [](const auto& a, const auto& b) { return a.rtt < b.rtt; });
            // Ease toward it, so the shared clock never jumps (remote motion would hitch).
            I.clockOffset += (best->offset - I.clockOffset) * 0.2;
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
    for (;;) {
        Address from;
        const int n = m_socket.receive(from, I.recvBuf.data(), I.recvBuf.size());
        if (n < 0) break;
        I.stats.bytesReceived += uint64_t(n);
        ++I.stats.packetsReceived;
        ByteReader r(I.recvBuf.data(), size_t(n));
        if (r.u32() != settings.protocolId) continue;
        const uint8_t type = r.u8();
        const uint64_t salt = r.u64();
        if (!r.ok()) continue;

        if (isHost() && type == kConnectRequest) {
            if (Conn* c = I.conn(from)) { // already in: the accept was lost
                if (c->salt == salt)
                    sendControl(from, kConnectAccept, salt, [&](ByteWriter& w) { w.u16(c->peer); w.f64(I.now); });
                continue;
            }
            if (int(I.conns.size()) + 1 >= settings.maxPeers) {
                sendControl(from, kConnectDeny, salt, noExtra);
                continue;
            }
            PeerId id = 1;
            while (I.conn(id)) ++id;
            Conn c;
            c.addr = from;
            c.peer = id;
            c.salt = salt;
            c.lastRecv = now;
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
            ByteWriter w;
            w.u16(id);
            w.u8(1);
            for (Conn& o : I.conns) queue(o, makeMessage(kPeer, w), true);
            I.conns.push_back(std::move(c));
            I.remotePeers.push_back(id);
            sendControl(from, kConnectAccept, salt, [&](ByteWriter& wr) { wr.u16(id); wr.f64(I.now); });
            log::info("net: peer ", id, " joined from ", from.toString());
            if (onPeerJoined) onPeerJoined(id);
            continue;
        }
        if (m_state == NetState::Connecting && from == I.hostAddr && salt == I.salt) {
            if (type == kConnectAccept) {
                const PeerId id = r.u16();
                const double hostTime = r.f64();
                if (!r.ok()) continue;
                Conn c;
                c.addr = from;
                c.peer = kHostPeer;
                c.salt = salt;
                c.lastRecv = now;
                const float rtt = float(now - I.lastRequest);
                c.rtt = std::clamp(rtt, 0.001f, 1.0f);
                I.clockOffset = hostTime + c.rtt * 0.5 - now;
                I.conns.push_back(std::move(c));
                I.remotePeers = {kHostPeer};
                m_localPeer = id;
                m_state = NetState::Connected;
                log::info("net: joined as peer ", id);
                if (onConnected) onConnected();
                if (onPeerJoined) onPeerJoined(kHostPeer);
            } else if (type == kConnectDeny) {
                log::warn("net: the host is full");
                m_state = NetState::Failed;
            }
            continue;
        }

        Conn* c = I.conn(from);
        if (!c || c->salt != salt) continue;
        if (type == kDisconnect) {
            if (isHost()) dropClient(size_t(c - I.conns.data()), "left");
            else lostHost("the host left");
            if (!m_socket.isOpen()) return;
            continue;
        }
        if (type != kData) continue;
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
            m_socket.close();
            return;
        }
        if (now - I.lastRequest > 0.25) {
            I.lastRequest = now;
            sendControl(I.hostAddr, kConnectRequest, I.salt, noExtra);
        }
        return;
    }

    // Timeouts.
    for (size_t i = I.conns.size(); i-- > 0;)
        if (now - I.conns[i].lastRecv > settings.timeout) {
            if (isHost()) dropClient(i, "timed out");
            else {
                lostHost("timed out");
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
        if (now - c.lastSend < interval) continue;
        c.lastSend = now;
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
            ByteWriter w;
            w.u32(settings.protocolId);
            w.u8(kData);
            w.u64(c.salt);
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
                if (w.size() + 5 + o.msg.payload.size() > kMaxPacket) { more = true; break; }
                w.u8(o.msg.kind | kReliableBit);
                w.u16(o.id);
                w.u16(uint16_t(o.msg.payload.size()));
                w.bytes(o.msg.payload);
                o.lastSent = now;
                rec.reliable.push_back(o.id);
            }
            for (; nextUnreliable < c.unreliable.size(); ++nextUnreliable) {
                const Message& u = c.unreliable[nextUnreliable];
                if (w.size() + 3 + u.payload.size() > kMaxPacket) { more = true; break; }
                w.u8(u.kind);
                w.u16(uint16_t(u.payload.size()));
                w.bytes(u.payload);
            }
            I.rawSend(settings, m_socket, c.addr, std::move(w.data));
            if (!more) break;
        }
        c.unreliable.clear(); // what didn't fit is stale by the next packet
    }
}

} // namespace voxel::net
