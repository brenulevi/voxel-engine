// Headless check of the engine's networking (voxel::net::NetSession) on this machine's loopback,
// under simulated packet loss, latency and jitter: one host and three clients in one process.
//
//   nettest [loss 0..1] [latency_ms] [jitter_ms]     (default 0.2 60 30)
//
// Also some duplicated and corrupted packets on the way, and at the end the security checks: a
// password, then an attacker throwing junk at the host and a client (random bytes, made-up headers,
// corrupted copies of real packets, a flood of join requests, a forged handshake) while the session
// carries on. Build it with -fsanitize=address,undefined to also catch memory errors.
//
// Checks: joining, the shared clock (every client has its own time base), reliable messages (all
// arrive, once, in order, relayed by the host), entity replication with interpolation (error
// against the true motion), late join (a client that joins later gets the existing entities), and
// leaving (the others see its entities and the peer go).
#include <voxel/net/NetSession.h>
#include <voxel/net/Socket.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <thread>
#include <vector>

using namespace voxel::net;

namespace {
// The true motion of the test entity: a circle at 80 m/s with a climb, banking.
NetTransform truth(double t) {
    const double w = 0.4, r = 200.0;
    NetTransform s;
    s.position = glm::vec3(float(r * std::cos(w * t)), float(500.0 + 10.0 * std::sin(0.7 * t)), float(r * std::sin(w * t)));
    s.velocity = glm::vec3(float(-r * w * std::sin(w * t)), float(7.0 * std::cos(0.7 * t)), float(r * w * std::cos(w * t)));
    const float heading = float(-w * t);
    s.rotation = glm::angleAxis(heading, glm::vec3(0, 1, 0)) * glm::angleAxis(0.5f, glm::vec3(0, 0, 1));
    s.angularVelocity = glm::vec3(0.0f, float(-w), 0.0f);
    return s;
}

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
    if (!ok) ++failures;
}
} // namespace

int main(int argc, char** argv) {
    NetSettings cfg;
    cfg.simulatedLoss = argc > 1 ? float(std::atof(argv[1])) : 0.2f;
    cfg.simulatedLatency = (argc > 2 ? float(std::atof(argv[2])) : 60.0f) / 1000.0f;
    cfg.simulatedJitter = (argc > 3 ? float(std::atof(argv[3])) : 30.0f) / 1000.0f;
    if (cfg.simulatedLoss > 0.0f) { // a bad network also duplicates and (rarely) corrupts packets
        cfg.simulatedDuplicate = 0.05f;
        cfg.simulatedCorruption = 0.01f;
    }
    std::vector<std::vector<uint8_t>> captured; // real packets, for the attacker to corrupt
    cfg.packetTap = [&captured](const Address&, std::span<const uint8_t> p) {
        if (captured.size() < 4000) captured.emplace_back(p.begin(), p.end());
    };
    std::printf("nettest: loss %.0f%%, latency %.0f ms + jitter %.0f ms (each way)\n", cfg.simulatedLoss * 100.0f,
                cfg.simulatedLatency * 1000.0f, cfg.simulatedJitter * 1000.0f);

    NetSession host(cfg);
    if (!host.host(0)) { std::printf("cannot open a UDP port\n"); return 1; }
    const Address hostAddr = Address::loopback(host.port());

    struct Client {
        std::unique_ptr<NetSession> s;
        double clockBase; // each client's own clock is offset from the host's
        std::vector<int> received; // reliable message numbers, in arrival order
        std::map<EntityId, int> spawned;
        int despawned = 0, peersLeft = 0;
    };
    std::vector<Client> clients(3);
    std::vector<int> hostReceived;
    for (int i = 0; i < 3; ++i) {
        Client& c = clients[size_t(i)];
        c.s = std::make_unique<NetSession>(cfg);
        c.clockBase = 1000.0 * (i + 1) + 0.123 * i;
        c.s->onMessage = [&c](PeerId, uint8_t type, ByteReader& r) { if (type == 7) c.received.push_back(int(r.u32())); };
        c.s->onEntitySpawned = [&c](EntityId id, PeerId, uint16_t kind, ByteReader&) { c.spawned[id] = kind; };
        c.s->onEntityDespawned = [&c](EntityId) { ++c.despawned; };
        c.s->onPeerLeft = [&c](PeerId) { ++c.peersLeft; };
    }
    host.onMessage = [&](PeerId, uint8_t type, ByteReader& r) { if (type == 7) hostReceived.push_back(int(r.u32())); };

    const double dt = 1.0 / 60.0;
    double t = 0.0;
    auto step = [&](double seconds, auto&& each) {
        for (double end = t + seconds; t < end; t += dt) {
            host.update(t);
            for (Client& c : clients)
                if (c.s->state() != NetState::Offline) c.s->update(t + c.clockBase);
            each();
            std::this_thread::sleep_for(std::chrono::microseconds(1000)); // let loopback deliver (packets arriving a step late skew the numbers)
        }
    };
    auto nothing = [] {};
    // Steps until done() or the time is up.
    auto stepUntil = [&](double seconds, auto&& done) {
        for (double end = t + seconds; t < end && !done();) step(dt, nothing);
    };

    std::printf("join:\n");
    clients[0].s->join(hostAddr);
    clients[1].s->join(hostAddr);
    stepUntil(5.0, [&] {
        return clients[0].s->state() != NetState::Connecting && clients[1].s->state() != NetState::Connecting &&
               host.peers().size() == 2 && clients[1].s->peers().size() == 2;
    });
    step(0.5, nothing);
    check(clients[0].s->state() == NetState::Connected && clients[1].s->state() == NetState::Connected, "two clients connected");
    check(host.peers().size() == 2, "host sees two peers");
    check(clients[1].s->peers().size() == 2, "client 2 sees the host and client 1");

    std::printf("clock:\n");
    step(3.0, nothing);
    double worst = 0.0;
    for (int i = 0; i < 2; ++i) worst = std::max(worst, std::abs(clients[size_t(i)].s->time() - host.time()));
    std::printf("  shared clock error: %.1f ms\n", worst * 1000.0);
    // The test steps at 60 Hz, so a ping is answered up to a step late: about a step of uncertainty.
    check(worst < 0.03, "clients agree with the host's clock within 30 ms (two 60 Hz steps)");

    std::printf("entity + reliable messages:\n");
    NetSession& owner = *clients[0].s;
    const EntityId plane = owner.spawnEntity(1, {});
    int sent = 0;
    double errSum = 0.0, errMax = 0.0, errHostMax = 0.0;
    int errN = 0, errOver1m = 0;
    step(10.0, [&] {
        owner.setEntityState(plane, truth(owner.time()));
        if (sent < 300 && int(t * 60.0) % 2 == 0) { // 30 messages a second
            ByteWriter w;
            w.u32(uint32_t(sent++));
            owner.send(kAllPeers, 7, w.data, true);
        }
        NetTransform got;
        NetSession& viewer = *clients[1].s;
        if (t > 7.0 && viewer.sampleEntity(plane, got)) {
            const double e = glm::length(got.position - truth(viewer.time() - viewer.entityDelay(plane)).position);
            errSum += e;
            errOver1m += e > 1.0 ? 1 : 0;
            errMax = std::max(errMax, e);
            ++errN;
        }
        if (t > 7.0 && host.sampleEntity(plane, got))
            errHostMax = std::max(errHostMax, double(glm::length(got.position - truth(host.time() - host.entityDelay(plane)).position)));
    });
    step(3.0, nothing); // let the last reliable messages through
    check(clients[1].spawned.count(plane) == 1, "client 2 got the entity (relayed by the host)");
    std::printf("  interpolation error at 80 m/s: mean %.2f m, max %.2f m (client 2, %.0f ms behind), max %.2f m (host, %.0f ms behind)\n",
                errN ? errSum / errN : -1.0, errMax, clients[1].s->entityDelay(plane) * 1000.0, errHostMax,
                host.entityDelay(plane) * 1000.0);
    // At 20% loss on both hops (client 1 to the host, the host to client 2), a run of lost states
    // longer than the delay + maxExtrapolation (about half a second) happens in a few percent of
    // runs and freezes the entity for a moment: a test of the network, not of the code. So: almost
    // always within a meter.
    std::printf("  %.2f%% of the time more than 1 m off\n", errN ? 100.0 * errOver1m / errN : 100.0);
    check(errN > 100 && errOver1m <= errN / 100, "client 2 shows the entity within 1 m of its true position 99% of the time");
    auto inOrder = [&](const std::vector<int>& v) {
        if (int(v.size()) != sent) return false;
        for (int i = 0; i < sent; ++i)
            if (v[size_t(i)] != i) return false;
        return true;
    };
    std::printf("  reliable: sent %d, host got %zu, client 2 got %zu\n", sent, hostReceived.size(), clients[1].received.size());
    check(inOrder(hostReceived), "host got every reliable message once, in order");
    check(inOrder(clients[1].received), "client 2 got every relayed reliable message once, in order");

    std::printf("late join:\n");
    clients[2].s->join(hostAddr);
    stepUntil(4.0, [&] { return clients[2].s->state() != NetState::Connecting; });
    step(1.0, [&] { owner.setEntityState(plane, truth(owner.time())); });
    NetTransform got;
    check(clients[2].spawned.count(plane) == 1, "a late joiner gets the existing entity");
    check(clients[2].s->sampleEntity(plane, clients[2].s->renderTime(), got), "and its state");

    std::printf("leave:\n");
    owner.disconnect();
    step(1.5, nothing);
    check(host.peers().size() == 2, "host sees the remaining two peers");
    check(clients[1].despawned == 1 && clients[2].despawned == 1, "the others lose the departed peer's entity");
    check(clients[1].peersLeft == 1, "and are told the peer left");

    std::printf("security:\n");
    {
        // A password: the wrong one (and none) can't join, the right one can.
        NetSettings pc = cfg;
        pc.password = "hunter2";
        NetSession guarded(pc);
        guarded.host(0);
        NetSettings wrong = cfg, none = cfg;
        wrong.password = "hunter3";
        NetSession a(wrong), b(none), c(pc);
        const Address at = Address::loopback(guarded.port());
        a.join(at);
        b.join(at);
        c.join(at);
        for (double end = t + 6.0; t < end; t += dt) {
            guarded.update(t);
            for (NetSession* x : {&a, &b, &c})
                if (x->state() == NetState::Connecting) x->update(t + 50.0);
                else if (x->state() == NetState::Connected) x->update(t + 50.0);
            if (a.state() != NetState::Connecting && b.state() != NetState::Connecting && c.state() == NetState::Connected) break;
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
        check(a.state() == NetState::Failed && a.failure() == NetFailure::WrongPassword, "a wrong password is refused");
        check(b.state() == NetState::Failed && b.failure() == NetFailure::WrongPassword, "no password is refused");
        check(c.state() == NetState::Connected && guarded.peers().size() == 1, "the right password joins");
    }
    {
        // The attacker: junk at the host and a client while client 2 sends reliable messages.
        UdpSocket evil;
        evil.open(0);
        std::mt19937 rng(1234);
        const Address victims[] = {hostAddr, Address::loopback(clients[1].s->port())};
        const uint32_t proto = NetSettings{}.protocolId;
        size_t junk = 0;
        auto sendJunk = [&](int count) {
            std::vector<uint8_t> p;
            for (int i = 0; i < count; ++i, ++junk) {
                const Address& to = victims[rng() % 2];
                const int kind = int(rng() % 4);
                p.clear();
                if (kind == 0) { // random bytes
                    p.resize(rng() % 1300);
                    for (auto& b : p) b = uint8_t(rng());
                } else if (kind == 1) { // our header, any type, random rest
                    p.resize(5 + rng() % 400);
                    for (auto& b : p) b = uint8_t(rng());
                    std::memcpy(p.data(), &proto, 4);
                    p[4] = uint8_t(rng() % 9);
                } else if (!captured.empty()) { // a real packet, corrupted (or as is, from the wrong address)
                    p = captured[rng() % captured.size()];
                    if (kind == 2 && !p.empty())
                        for (int f = 0, n = 1 + int(rng() % 4); f < n; ++f) p[rng() % p.size()] ^= uint8_t(1u << (rng() % 8));
                    if (kind == 3 && p.size() > 6 && rng() % 2) p.resize(rng() % p.size()); // cut short
                }
                evil.send(to, p.data(), p.size());
            }
        };
        const uint64_t rejectedBefore = host.stats().packetsRejected;
        const uint64_t hostSentBefore = host.stats().packetsSent;
        NetSession& talker = *clients[1].s;
        const size_t hostGotBefore = hostReceived.size();
        int sentNow = 0;
        step(4.0, [&] {
            sendJunk(40); // 2400 a second
            if (sentNow < 100) {
                ByteWriter w;
                w.u32(uint32_t(1000000 + sentNow++));
                talker.send(kHostPeer, 7, w.data, true);
            }
        });
        // A flood of join requests (a real-looking request each time).
        const uint64_t floodSentBefore = host.stats().packetsSent;
        double floodStart = t;
        step(2.0, [&] {
            for (int i = 0; i < 100; ++i) {
                std::vector<uint8_t> req(256, 0);
                std::memcpy(req.data(), &proto, 4);
                req[4] = 1;  // connect request
                req[5] = 1;  // version
                for (size_t k = 6; k < 46; ++k) req[k] = uint8_t(rng());
                evil.send(hostAddr, req.data(), req.size());
            }
        });
        const double floodSeconds = t - floodStart;
        const uint64_t answers = host.stats().packetsSent - floodSentBefore;
        // A forged handshake response (made-up token).
        for (int i = 0; i < 50; ++i) {
            std::vector<uint8_t> resp(4 + 1 + 8 + 32 + 32 + 8 + 26);
            for (auto& b : resp) b = uint8_t(rng());
            std::memcpy(resp.data(), &proto, 4);
            resp[4] = 7;
            evil.send(hostAddr, resp.data(), resp.size());
        }
        step(3.0, nothing);
        int got = 0;
        bool inOrder = true;
        for (size_t i = hostGotBefore; i < hostReceived.size(); ++i) {
            if (hostReceived[i] >= 1000000) {
                inOrder = inOrder && hostReceived[i] == 1000000 + got;
                ++got;
            }
        }
        std::printf("  attacker sent %zu junk packets, the host rejected %llu; %llu answers to the flood (%.1f s)\n", junk,
                    (unsigned long long)(host.stats().packetsRejected - rejectedBefore), (unsigned long long)answers, floodSeconds);
        check(host.state() == NetState::Hosting && talker.state() == NetState::Connected, "host and clients survive the junk");
        check(host.peers().size() == 2, "nobody got in or was thrown out");
        check(got == 100 && inOrder, "messages sent during the attack all arrive, once, in order");
        (void)hostSentBefore;
        check(double(answers) < floodSeconds * 500.0 + 400.0 + 200.0, "the host answers join floods only at its rate limit");
    }

    const NetStats s = host.stats();
    std::printf("host: %llu packets sent, %llu received, %.1f KB sent, rtt %.0f ms\n", (unsigned long long)s.packetsSent,
                (unsigned long long)s.packetsReceived, double(s.bytesSent) / 1024.0, s.rttMs);
    std::printf(failures ? "nettest: %d FAILED\n" : "nettest: all passed\n", failures);
    return failures ? 1 : 0;
}
