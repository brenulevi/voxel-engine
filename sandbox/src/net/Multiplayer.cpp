#include "net/Multiplayer.h"
#include "vehicles/Airplane.h"
#include "voxel/core/Log.h"
#include "voxel/physics/PhysicsWorld.h"
#include "voxel/world/Scene.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace game {
using namespace voxel::net;

namespace {
bool finite(glm::vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
// Distance from p to the segment a-b.
float segmentDistance(glm::vec3 p, glm::vec3 a, glm::vec3 b) {
    const glm::vec3 ab = b - a;
    const float l2 = glm::dot(ab, ab);
    const float t = l2 > 0.0f ? std::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
    return glm::distance(p, a + ab * t);
}
} // namespace

Multiplayer::Multiplayer() {
    m_net.onMessage = [this](PeerId from, uint8_t type, ByteReader& r) { onMessage(from, type, r); };
    m_net.onEntitySpawned = [this](EntityId id, PeerId owner, uint16_t kind, ByteReader& spawn) {
        if (kind != kAirplane) return;
        Remote& r = m_remotes[id]; // built at its first state (fixedUpdate)
        r.owner = owner;
        const uint8_t flags = spawn.u8();
        r.bot = spawn.ok() && (flags & 1) != 0;
    };
    m_net.onEntityDespawned = [this](EntityId id) { m_despawned.push_back(id); };
    // Host: every state a player reports for an airplane goes through its flight check.
    m_net.onEntityState = [this](EntityId id, PeerId, double t, const NetTransform& s) {
        if (!m_net.isHost()) return;
        auto it = m_remotes.find(id);
        if (it == m_remotes.end()) return;
        FlightCheck& f = it->second.flight;
        f.limits = flightLimits;
        f.groundHeight = groundHeight;
        const int before = f.violations();
        f.state(t, s);
        if (f.violations() != before)
            voxel::log::info("Multiplayer: player ", it->second.owner, "'s airplane ", f.lastViolation(), f.trusted(m_net.time()) ? "" : " (not trusted)");
    };
    m_net.onPeerJoined = [this](PeerId peer) {
        voxel::log::info("Multiplayer: player ", peer, " joined");
        if (!m_net.isHost()) return;
        // What happened before they came: the craters, the damage every airplane took, the fires.
        for (const Blast& b : m_blasts) sendBlast(peer, b);
        for (const auto& [id, r] : m_remotes)
            for (const Hit& h : r.hits) sendHit(peer, kNoPeer, id, h);
        for (const auto& [object, e] : m_local)
            for (const Hit& h : e.hits) sendHit(peer, kNoPeer, e.id, h);
        for (const auto& [id, f] : m_fires)
            if (f.burning) sendFire(peer, id, f);
        sendDayClock(peer); // and the time of day
    };
    m_net.onPeerLeft = [](PeerId peer) { voxel::log::info("Multiplayer: player ", peer, " left"); };
    m_net.onConnected = [this] { voxel::log::info("Multiplayer: joined as player ", m_net.localPeer()); };
    m_net.onDisconnected = [] { voxel::log::info("Multiplayer: disconnected"); };
}

Multiplayer::~Multiplayer() = default; // the scene (and the remote airplanes in it) goes away on its own

void Multiplayer::readEnv() {
    if (const char* v = std::getenv("NET_LOSS")) m_net.settings.simulatedLoss = float(std::atof(v));
    if (const char* v = std::getenv("NET_LATENCY")) m_net.settings.simulatedLatency = float(std::atof(v)) / 1000.0f;
    if (const char* v = std::getenv("NET_JITTER")) m_net.settings.simulatedJitter = float(std::atof(v)) / 1000.0f;
    if (const char* v = std::getenv("NET_PASSWORD")) m_net.settings.password = v;
    if (const char* v = std::getenv("NET_HOST")) host(uint16_t(std::atoi(v)));
    else if (const char* j = std::getenv("NET_JOIN")) join(j);
}

bool Multiplayer::host(uint16_t port) {
    m_blasts.clear();
    m_blastBudget.clear();
    m_roundBudget.clear();
    m_fires.clear();
    m_hitsRejected = 0;
    m_hostPort = port;
    return m_net.host(port);
}

bool Multiplayer::join(const std::string& address) {
    m_blasts.clear();
    m_fires.clear();
    m_hostDayClock = false; // ours until the host's arrives
    std::snprintf(m_joinAddress, sizeof(m_joinAddress), "%s", address.c_str());
    auto addr = Address::parse(address);
    if (!addr) {
        voxel::log::error("Multiplayer: can't read the address '", address, "' (host:port)");
        return false;
    }
    return m_net.join(*addr);
}

void Multiplayer::leave(voxel::Scene& scene) {
    m_net.disconnect();
    for (auto& [id, r] : m_remotes)
        if (r.object && scene.contains(r.object)) scene.remove(r.object);
    m_remotes.clear();
    m_despawned.clear();
    m_local.clear();
    m_fires.clear();
    m_roundBudget.clear();
    m_hostDayClock = false; // the day goes on, ours now (moved to the local clock at the next update)
}

void Multiplayer::despawnLocal() {
    for (const auto& [object, e] : m_local) {
        if (m_net.online()) m_net.despawnEntity(e.id);
        m_fires.erase(e.id);
        m_roundBudget.erase(e.id);
    }
    m_local.clear();
}

void Multiplayer::sceneCleared() {
    for (auto& [id, r] : m_remotes) r.object = nullptr;
    despawnLocal();
}

void Multiplayer::dropRemote(voxel::Scene& scene, EntityId id) {
    auto it = m_remotes.find(id);
    if (it == m_remotes.end()) return;
    if (it->second.object && scene.contains(it->second.object)) scene.remove(it->second.object);
    m_remotes.erase(it);
    m_fires.erase(id);
    m_roundBudget.erase(id);
}

void Multiplayer::record(PoseHistory& h, const Pose& p, double keep) {
    if (!h.empty() && p.t <= h.back().t) return; // (time only goes on)
    h.push_back(p);
    while (h.size() > 2 && h.front().t < p.t - keep) h.pop_front();
}

void Multiplayer::update(voxel::Scene& scene, std::span<const LocalPlane> localPlanes, double now) {
    m_scene = &scene;
    m_localNow = now;
    updateNet(scene, localPlanes);
    // The day clock is timed on clockNow(), which jumps when we go online or offline (the shared
    // clock is the host's): our own day clock is moved with it, so the hour carries on. (The host's,
    // once a client has it, is timed on the shared clock already.)
    const double c = clockNow();
    if (m_lastLocalNow >= 0.0 && !m_hostDayClock) {
        const double jump = c - (m_lastClock + (now - m_lastLocalNow));
        if (std::abs(jump) > 0.25) m_dayClock.since += jump;
    }
    m_lastClock = c;
    m_lastLocalNow = now;
}

void Multiplayer::updateNet(voxel::Scene& scene, std::span<const LocalPlane> localPlanes) {
    const double now = m_localNow;
    if (m_net.state() == NetState::Offline) return;

    // Our airplanes: an entity each, a new one when one is respawned, gone when it is.
    if (m_net.online()) {
        for (auto it = m_local.begin(); it != m_local.end();) {
            const bool still = std::any_of(localPlanes.begin(), localPlanes.end(), [&](const LocalPlane& p) {
                return p.object == it->first && p.serial == it->second.serial;
            });
            if (still) {
                ++it;
            } else {
                m_net.despawnEntity(it->second.id);
                m_fires.erase(it->second.id);
                m_roundBudget.erase(it->second.id);
                it = m_local.erase(it);
            }
        }
        for (const LocalPlane& p : localPlanes) {
            if (!p.object) continue;
            LocalEntity& e = m_local[p.object];
            if (!e.id) {
                ByteWriter spawn;
                spawn.u8(p.bot ? 1 : 0);
                e.id = m_net.spawnEntity(kAirplane, spawn.data);
                e.serial = p.serial;
            }
            NetTransform t;
            t.position = p.object->position;
            t.rotation = p.object->rotation;
            if (p.object->physicsBody != voxel::kInvalidBody) {
                t.velocity = scene.physics().pointVelocity(p.object->physicsBody, p.object->position);
                t.angularVelocity = scene.physics().angularVelocity(p.object->physicsBody);
            }
            const uint8_t flags = p.trigger ? 1 : 0; // extra state: 1 = its guns are firing
            // Stamped with the end of the last physics step (where it is now), not the frame's time:
            // the host checks the motion against the clock.
            const double at = m_stepTime > 0.0f ? simTime() : m_net.time();
            m_net.setEntityState(e.id, t, std::span<const uint8_t>(&flags, 1), at);
            e.trigger = p.trigger;
            record(e.poses, {at, t.position, t.rotation, t.velocity, p.trigger}, hitRules.history);
        }
    }

    m_net.update(now);
    m_netTime = m_net.time();
    m_stepTime = 0.0f;
    if (m_net.state() == NetState::Failed || m_net.state() == NetState::Offline) {
        leave(scene);
        return;
    }
    for (EntityId id : m_despawned) dropRemote(scene, id);
    m_despawned.clear();
}

void Multiplayer::fixedUpdate(voxel::Scene& scene, float dt) {
    if (!m_net.online()) return;
    m_stepTime += dt;
    for (auto& [id, r] : m_remotes) {
        // Where it was entityDelay ago, at the end of this step.
        const double t = m_netTime + m_stepTime - m_net.entityDelay(id);
        NetTransform tr;
        std::vector<uint8_t> extra;
        if (!m_net.sampleEntity(id, t, tr, &extra)) continue;
        r.trigger = !extra.empty() && (extra[0] & 1) != 0;
        record(r.poses, {t, tr.position, tr.rotation, tr.velocity, r.trigger}, hitRules.history);
        if (r.object && !scene.contains(r.object)) r.object = nullptr; // blasted apart: a new one
        if (!r.object) {
            AirplaneModel model = buildTrainerAirplane();
            model.object.name = (r.bot ? "bot of player " : "player ") + std::to_string(r.owner);
            model.object.position = tr.position;
            model.object.rotation = tr.rotation;
            r.object = &scene.add(std::move(model.object), voxel::BodyType::Kinematic);
            r.lights = NavLights::fromObject(*r.object);
            // A new copy: the damage it took so far (joined late, or the copy was built again).
            if (applyHit)
                for (const Hit& h : r.hits) applyHit(*r.object, h.point, h.radius, h.strength, true);
            voxel::log::info("Multiplayer: player ", r.owner, "'s airplane at (", tr.position.x, ", ", tr.position.y, ", ",
                             tr.position.z, ")", r.hits.empty() ? "" : ", with its damage");
            continue;
        }
        scene.moveKinematic(*r.object, tr.position, tr.rotation, dt);
    }
}

// --- Blasts --------------------------------------------------------------------------------------

void Multiplayer::blast(glm::vec3 at, float radius, float strength, bool alreadyApplied) {
    const Blast b{at, radius, strength, m_net.localPeer(), alreadyApplied};
    if (m_net.isHost()) {
        hostBlast(b);
    } else if (m_net.online()) {
        ByteWriter w;
        w.vec3(at);
        w.f32(radius);
        w.f32(strength);
        w.u8(alreadyApplied ? 1 : 0);
        m_net.send(kHostPeer, kBlastRequest, w.data);
    } else if (!alreadyApplied && applyBlast) {
        applyBlast(at, radius, strength);
    }
}

void Multiplayer::hostBlast(const Blast& b) {
    const bool mine = b.by == m_net.localPeer();
    if (!(mine && b.appliedByOwner) && applyBlast) applyBlast(b.at, b.radius, b.strength);
    m_blasts.push_back(b);
    sendBlast(kAllPeers, b);
}

void Multiplayer::sendBlast(PeerId to, const Blast& b) {
    ByteWriter w;
    w.vec3(b.at);
    w.f32(b.radius);
    w.f32(b.strength);
    w.u16(b.by);
    w.u8(b.appliedByOwner ? 1 : 0);
    m_net.send(to, kBlast, w.data);
}

// --- Messages ------------------------------------------------------------------------------------

void Multiplayer::onMessage(PeerId from, uint8_t type, ByteReader& r) {
    if (type == kBlastRequest && m_net.isHost()) {
        Blast b;
        b.at = r.vec3();
        b.radius = std::clamp(r.f32(), 0.1f, 20.0f); // no 1 km blasts
        b.strength = std::clamp(r.f32(), 0.0f, 5.0f);
        b.appliedByOwner = r.u8() != 0;
        b.by = from;
        // The host's rules: real numbers, near the world, and at most a few blasts a second each.
        if (!r.ok() || !finite(b.at) || glm::any(glm::greaterThan(glm::abs(b.at), glm::vec3(1e6f))) || !std::isfinite(b.radius) ||
            !std::isfinite(b.strength))
            return;
        auto& budget = m_blastBudget[from];
        const double now = m_net.time();
        budget.tokens = std::min(kBlastBurst, budget.tokens + float(now - budget.time) * kBlastsPerSecond);
        budget.time = now;
        if (budget.tokens < 1.0f) return;
        budget.tokens -= 1.0f;
        hostBlast(b);
    } else if (type == kHitRequest && m_net.isHost()) {
        const EntityId shooter = r.u32(), target = r.u32();
        Round round;
        round.id = r.u32();
        round.fireTime = r.f64();
        round.firePos = r.vec3();
        round.fireVel = r.vec3();
        round.hitTime = r.f64();
        round.targetTime = r.f64();
        Hit h;
        h.point = r.vec3();
        h.radius = r.f32();
        h.strength = r.f32();
        if (!r.ok() || !checkHit(from, shooter, target, h, round)) {
            if (!r.ok()) m_lastRejection = "malformed";
            if (m_hitsRejected++ < 50) voxel::log::info("Multiplayer: refused a gun hit from player ", from, ": ", m_lastRejection);
            return;
        }
        hostHit(from, target, h);
    } else if (type == kHit && !m_net.isHost() && from == kHostPeer) {
        const EntityId target = r.u32();
        const PeerId by = r.u16();
        const bool old = r.u8() != 0;
        Hit h;
        h.point = r.vec3();
        h.radius = r.f32();
        h.strength = r.f32();
        if (!r.ok() || !finite(h.point) || !std::isfinite(h.radius) || !std::isfinite(h.strength)) return;
        std::vector<Hit>* rec = hitRecord(target);
        if (!rec) rec = &m_remotes[target].hits; // an airplane we don't know yet (joining): for its copy
        rec->push_back(h);
        if (!applyHit) return;
        voxel::VoxelObject* o = entityObject(target);
        if (!o) return;
        const bool ours = by == m_net.localPeer();
        const bool targetIsOurs = m_local.count(o) != 0;
        if (ours && targetIsOurs) return; // we made that hole ourselves already
        // Ours on someone else's airplane: the host said yes, now the hole (we showed the sparks).
        applyHit(*o, h.point, h.radius, h.strength, old || ours);
    } else if (type == kFire && !m_net.isHost() && from == kHostPeer) {
        const EntityId id = r.u32();
        Fire f;
        f.burning = r.u8() != 0;
        f.point = r.vec3();
        if (!r.ok() || !finite(f.point)) return;
        m_fires[id] = f;
    } else if (type == kDayClock && !m_net.isHost() && from == kHostPeer) {
        DayClock c;
        c.hour = r.f64();
        c.since = r.f64();
        c.hoursPerSecond = r.f32();
        if (!r.ok() || !std::isfinite(c.hour) || !std::isfinite(c.since) || !std::isfinite(c.hoursPerSecond)) return;
        c.hoursPerSecond = std::clamp(c.hoursPerSecond, 0.0f, DayClock::speedForDay(1.0f));
        c.set(c.hour, c.since); // (wraps the hour)
        m_dayClock = c;
        m_hostDayClock = true;
        const int minutes = int(hour() * 60.0) % (24 * 60);
        voxel::log::info("Multiplayer: the host's time of day, ", minutes / 60, "h", minutes % 60, ", a day lasts ",
                         c.dayMinutes(), " min");
    } else if (type == kBlast) {
        Blast b;
        b.at = r.vec3();
        b.radius = r.f32();
        b.strength = r.f32();
        b.by = r.u16();
        b.appliedByOwner = r.u8() != 0;
        if (!r.ok()) return;
        m_blasts.push_back(b);
        if (b.by == m_net.localPeer() && b.appliedByOwner) return; // our own crash, made already
        if (applyBlast) applyBlast(b.at, b.radius, b.strength);
    }
}

void Multiplayer::emitLights(float alpha, double time, std::vector<voxel::LightSprite>& sprites,
                             std::vector<voxel::PointLight>& lights) const {
    for (const auto& [id, r] : m_remotes)
        if (r.object && r.lights.valid) r.lights.emit(*r.object, alpha, time, sprites, lights);
}

std::vector<Multiplayer::RemotePlane> Multiplayer::remotePlanes() const {
    std::vector<RemotePlane> out;
    for (const auto& [id, r] : m_remotes)
        if (r.object) out.push_back({r.owner, r.object, r.bot, r.trigger});
    return out;
}

// --- Gun hits ------------------------------------------------------------------------------------

EntityId Multiplayer::entityOf(const voxel::VoxelObject* object) const {
    if (!object) return 0;
    if (auto it = m_local.find(object); it != m_local.end()) return it->second.id;
    for (const auto& [id, r] : m_remotes)
        if (r.object == object) return id;
    return 0;
}

voxel::VoxelObject* Multiplayer::entityObject(EntityId id) const {
    const voxel::VoxelObject* found = nullptr;
    if (auto it = m_remotes.find(id); it != m_remotes.end()) found = it->second.object;
    else
        for (const auto& [object, e] : m_local)
            if (e.id == id) found = object;
    if (!found || !m_scene) return nullptr;
    for (const auto& o : m_scene->objects()) // (the scene's own, changeable pointer to it)
        if (o.get() == found) return o.get();
    return nullptr;
}

std::vector<Multiplayer::Hit>* Multiplayer::hitRecord(EntityId id) {
    if (auto it = m_remotes.find(id); it != m_remotes.end()) return &it->second.hits;
    for (auto& [object, e] : m_local)
        if (e.id == id) return &e.hits;
    return nullptr;
}

bool Multiplayer::poseAt(EntityId id, double t, Pose& out) const {
    // A remote one in the last second and a half or so: straight from the states it sent.
    if (auto it = m_remotes.find(id); it != m_remotes.end() && m_net.time() - t < 1.7) {
        NetTransform tr;
        std::vector<uint8_t> extra;
        if (m_net.sampleEntity(id, t, tr, &extra)) {
            out = {t, tr.position, tr.rotation, tr.velocity, !extra.empty() && (extra[0] & 1) != 0};
            return true;
        }
    }
    // Else from what we kept.
    const PoseHistory* h = nullptr;
    if (auto it = m_remotes.find(id); it != m_remotes.end()) h = &it->second.poses;
    else
        for (const auto& [object, e] : m_local)
            if (e.id == id) h = &e.poses;
    if (!h || h->empty()) return false;
    constexpr double kEdge = 0.12; // s past either end still counted (frame times)
    if (t < h->front().t - kEdge || t > h->back().t + kEdge) return false;
    if (t <= h->front().t) {
        out = h->front();
        return true;
    }
    if (t >= h->back().t) {
        out = h->back();
        out.position += out.velocity * float(t - out.t);
        return true;
    }
    for (size_t i = 0; i + 1 < h->size(); ++i) {
        const Pose& a = (*h)[i];
        const Pose& b = (*h)[i + 1];
        if (t > b.t) continue;
        const float f = float((t - a.t) / std::max(b.t - a.t, 1e-6));
        out = {t, glm::mix(a.position, b.position, f), glm::slerp(a.rotation, b.rotation, f), glm::mix(a.velocity, b.velocity, f),
               a.trigger || b.trigger};
        return true;
    }
    return false;
}

bool Multiplayer::hit(const voxel::VoxelObject* target, const voxel::VoxelObject* shooter, glm::vec3 localPoint, float radius,
                      float strength, const Round& round) {
    if (!m_net.online() || !target || !shooter) return false;
    const EntityId targetId = entityOf(target);
    const auto s = m_local.find(shooter); // (we only fire our own guns)
    if (!targetId || s == m_local.end()) return false;
    const Hit h{localPoint, radius, strength};
    if (m_net.isHost()) {
        hostHit(m_net.localPeer(), targetId, h);
        return true;
    }
    ByteWriter w;
    w.u32(s->second.id);
    w.u32(targetId);
    w.u32(round.id);
    w.f64(round.fireTime);
    w.vec3(round.firePos);
    w.vec3(round.fireVel);
    w.f64(round.hitTime);
    // When we saw the target where the round met it: remote airplanes are shown entityDelay late.
    w.f64(m_local.count(target) ? round.hitTime : round.hitTime - m_net.entityDelay(targetId));
    w.vec3(localPoint);
    w.f32(radius);
    w.f32(strength);
    m_net.send(kHostPeer, kHitRequest, w.data);
    return true;
}

bool Multiplayer::deferHole(const voxel::VoxelObject* target) const {
    return m_net.online() && !m_net.isHost() && target && !m_local.count(target);
}

bool Multiplayer::checkHit(PeerId from, EntityId shooter, EntityId target, const Hit& h, const Round& round) {
    const HitRules& k = hitRules;
    auto no = [&](const char* why) {
        m_lastRejection = why;
        return false;
    };
    // Sane numbers: a gun hit, not a bomb.
    if (!finite(h.point) || !finite(round.firePos) || !finite(round.fireVel) || !std::isfinite(h.radius) ||
        !std::isfinite(h.strength) || !std::isfinite(round.fireTime) || !std::isfinite(round.hitTime) ||
        !std::isfinite(round.targetTime))
        return no("not numbers");
    if (h.radius <= 0.0f || h.radius > k.maxRadius || h.strength < 0.0f || h.strength > k.maxStrength) return no("too big");
    // The shooter is an airplane of the one asking (and not the target: fires are the host's).
    if (NetSession::ownerOf(shooter) != from) return no("not their airplane");
    if (auto it = m_remotes.find(shooter); it != m_remotes.end() && !it->second.flight.trusted(m_net.time()))
        return no("its flight isn't believable");
    if (shooter == target) return no("shooting itself");
    const voxel::VoxelObject* o = entityObject(target);
    if (!o) return no("no such target");
    if (glm::any(glm::lessThan(h.point, glm::vec3(-2.0f))) || glm::any(glm::greaterThan(h.point, glm::vec3(o->dims()) + 2.0f)))
        return no("outside the target");
    // Times that make sense: fired, then hit while the round still flies; recent enough to check.
    const double now = m_net.time();
    if (round.hitTime < round.fireTime || round.hitTime - round.fireTime > k.round.maxLife + 0.05) return no("bad times");
    if (round.hitTime > now + 0.5 || round.fireTime < now - k.history + 0.2) return no("too old or in the future");
    if (round.targetTime > round.hitTime + 0.05 || round.targetTime < round.hitTime - 1.5) return no("bad target time");
    // The shooter was there, firing, and the round left along its guns at their muzzle velocity.
    Pose sp;
    if (!poseAt(shooter, round.fireTime, sp)) return no("no record of the shooter then");
    bool trigger = sp.trigger;
    for (double dt : {-0.15, 0.15}) {
        Pose q;
        if (poseAt(shooter, round.fireTime + dt, q)) trigger = trigger || q.trigger;
    }
    if (!trigger) return no("its guns weren't firing");
    if (glm::distance(round.firePos, sp.position) > k.muzzleSlack) return no("not from its guns");
    const glm::vec3 rel = round.fireVel - sp.velocity;
    const float speed = glm::length(rel), mv = k.round.muzzleVelocity;
    if (std::abs(speed - mv) > k.speedSlack * mv) return no("wrong muzzle velocity");
    const glm::vec3 nose = sp.rotation * glm::vec3(0, 0, -1);
    if (glm::dot(rel / std::max(speed, 1e-3f), nose) < std::cos(k.boreSlack)) return no("not along its guns");
    // Flown again: the round passes through the target where it says, the target where it was.
    Pose tp;
    if (!poseAt(target, round.targetTime, tp)) return no("no record of the target then");
    const glm::vec3 at = glm::vec3(voxel::VoxelObject::makeLocalToWorld(tp.position, tp.rotation, o->voxelSize(), o->dims()) *
                                   glm::vec4(h.point, 1.0f));
    constexpr float kStep = 1.0f / 60.0f;
    glm::vec3 p = round.firePos, v = round.fireVel, before = p;
    double t = round.fireTime;
    while (t + kStep < round.hitTime) {
        before = p;
        ballistics::step(k.round, p, v, kStep);
        t += kStep;
    }
    ballistics::step(k.round, p, v, float(round.hitTime - t));
    // (It may have gone on through the airplane, up to its length, making more holes.)
    const glm::vec3 dir = glm::length(v) > 1.0f ? glm::normalize(v) : glm::vec3(0.0f);
    const float slack = k.pathSlack + glm::length(tp.velocity) * kStep;
    if (segmentDistance(at, before, p + dir * glm::length(o->worldSize())) > slack) return no("the round doesn't pass there");
    // No more rounds than its guns fire, no more holes than a round makes.
    RoundBudget& b = m_roundBudget[shooter];
    for (auto it = b.holes.begin(); it != b.holes.end();)
        it = now - it->second.second > 6.0 ? b.holes.erase(it) : std::next(it);
    if (auto it = b.holes.find(round.id); it != b.holes.end()) {
        if (it->second.first >= k.maxHoles) return no("too many holes for one round");
        ++it->second.first;
    } else {
        const float burst = k.roundsPerSecond * 1.5f;
        b.tokens = b.time < 0.0 ? burst : std::min(burst, b.tokens + float(now - b.time) * k.roundsPerSecond);
        b.time = now;
        if (b.tokens < 1.0f) return no("more rounds than its guns fire");
        b.tokens -= 1.0f;
        b.holes[round.id] = {1, now};
    }
    return true;
}

void Multiplayer::hostHit(PeerId by, EntityId target, const Hit& h) {
    if (std::vector<Hit>* rec = hitRecord(target)) rec->push_back(h);
    if (by != m_net.localPeer() && applyHit)
        if (voxel::VoxelObject* o = entityObject(target)) applyHit(*o, h.point, h.radius, h.strength, false);
    sendHit(kAllPeers, by, target, h);
}

void Multiplayer::sendHit(PeerId to, PeerId by, EntityId target, const Hit& h) {
    ByteWriter w;
    w.u32(target);
    w.u16(by);
    w.u8(by == kNoPeer ? 1 : 0); // an old one (for a late joiner): quietly
    w.vec3(h.point);
    w.f32(h.radius);
    w.f32(h.strength);
    m_net.send(to, kHit, w.data);
}

bool Multiplayer::flightTrusted(const voxel::VoxelObject* remoteAirplane) const {
    for (const auto& [id, r] : m_remotes)
        if (r.object == remoteAirplane) return r.flight.trusted(m_net.time());
    return true;
}

std::vector<Multiplayer::FlightReport> Multiplayer::flightReports() const {
    std::vector<FlightReport> out;
    for (const auto& [id, r] : m_remotes)
        out.push_back({r.owner, r.bot, r.flight.trusted(m_net.time()), r.flight.suspicion(), r.flight.violations(), r.flight.lastViolation()});
    return out;
}

// --- Fire ----------------------------------------------------------------------------------------

void Multiplayer::setFire(const voxel::VoxelObject* airplane, bool burning, glm::vec3 localPoint) {
    if (!m_net.isHost()) return;
    const EntityId id = entityOf(airplane);
    if (!id) return;
    Fire& f = m_fires[id];
    f = {burning, localPoint};
    sendFire(kAllPeers, id, f);
}

void Multiplayer::fireHit(const voxel::VoxelObject* airplane, glm::vec3 localPoint, float radius, float strength) {
    if (!m_net.isHost()) return;
    if (const EntityId id = entityOf(airplane)) hostHit(m_net.localPeer(), id, {localPoint, radius, strength});
}

bool Multiplayer::fireOf(const voxel::VoxelObject* airplane, glm::vec3& localPoint) const {
    const auto it = m_fires.find(entityOf(airplane));
    if (it == m_fires.end() || !it->second.burning) return false;
    localPoint = it->second.point;
    return true;
}

void Multiplayer::sendFire(PeerId to, EntityId id, const Fire& f) {
    ByteWriter w;
    w.u32(id);
    w.u8(f.burning ? 1 : 0);
    w.vec3(f.point);
    m_net.send(to, kFire, w.data);
}

// --- Time of day ---------------------------------------------------------------------------------

bool Multiplayer::setHour(double hour) {
    if (!dayClockAuthority() || !std::isfinite(hour)) return false;
    m_dayClock.set(hour, clockNow());
    if (m_net.online()) sendDayClock(kAllPeers);
    return true;
}

bool Multiplayer::setDaySpeed(float hoursPerSecond) {
    if (!dayClockAuthority() || !std::isfinite(hoursPerSecond)) return false;
    m_dayClock.setSpeed(std::clamp(hoursPerSecond, 0.0f, DayClock::speedForDay(1.0f)), clockNow());
    if (m_net.online()) sendDayClock(kAllPeers);
    return true;
}

void Multiplayer::sendDayClock(PeerId to) {
    ByteWriter w;
    w.f64(m_dayClock.hour);
    w.f64(m_dayClock.since);
    w.f32(m_dayClock.hoursPerSecond);
    m_net.send(to, kDayClock, w.data);
}

// --- Panel ---------------------------------------------------------------------------------------

void Multiplayer::ui(voxel::Scene& scene) {
    if (!ImGui::CollapsingHeader("Multiplayer")) return;
    const NetState s = m_net.state();
    if (s == NetState::Offline || s == NetState::Failed) {
        if (s == NetState::Failed) {
            const NetFailure f = m_net.failure();
            ImGui::TextColored({1.0f, 0.4f, 0.3f, 1.0f}, "%s",
                               f == NetFailure::WrongPassword ? "Wrong password"
                               : f == NetFailure::Full       ? "The game is full"
                               : f == NetFailure::Socket     ? "Couldn't open the port"
                                                             : "No answer from the host");
        }
        static char password[64] = "";
        if (password[0] == 0 && !m_net.settings.password.empty())
            std::snprintf(password, sizeof(password), "%s", m_net.settings.password.c_str());
        if (ImGui::InputText("Password", password, sizeof(password), ImGuiInputTextFlags_Password))
            m_net.settings.password = password;
        ImGui::InputInt("Port", &m_hostPort);
        if (ImGui::Button("Host")) host(uint16_t(std::clamp(m_hostPort, 1, 65535)));
        ImGui::InputText("Address", m_joinAddress, sizeof(m_joinAddress));
        if (ImGui::Button("Join")) join(m_joinAddress);
        ImGui::SliderFloat("Simulated loss", &m_net.settings.simulatedLoss, 0.0f, 0.5f);
        float latency = m_net.settings.simulatedLatency * 1000.0f;
        if (ImGui::SliderFloat("Simulated latency (ms)", &latency, 0.0f, 300.0f)) m_net.settings.simulatedLatency = latency / 1000.0f;
        return;
    }
    if (s == NetState::Connecting) {
        ImGui::Text("Joining %s...", m_joinAddress);
    } else {
        const NetStats st = m_net.stats();
        ImGui::Text("%s, player %u, port %u", m_net.isHost() ? "Hosting" : "Joined", unsigned(m_net.localPeer()), unsigned(m_net.port()));
        ImGui::Text("%d connected, rtt %.0f ms, %zu remote airplanes", st.peers, st.rttMs, m_remotes.size());
        ImGui::Text("Sent %.1f KB, received %.1f KB, %d unacknowledged", st.bytesSent / 1024.0, st.bytesReceived / 1024.0, st.reliablePending);
        for (const auto& [id, r] : m_remotes) {
            const auto f = m_fires.find(id);
            ImGui::Text("  player %u%s: %.0f ms behind, %zu hits taken%s", unsigned(r.owner), r.bot ? " (bot)" : "",
                        m_net.entityDelay(id) * 1000.0f, r.hits.size(), f != m_fires.end() && f->second.burning ? ", burning" : "");
        }
        if (m_net.isHost()) {
            ImGui::Text("Gun hits refused by the host's checks: %d%s%s", m_hitsRejected, m_lastRejection.empty() ? "" : " (last: ",
                        m_lastRejection.empty() ? "" : (m_lastRejection + ")").c_str());
            for (const FlightReport& f : flightReports())
                if (f.violations > 0)
                    ImGui::TextColored(f.trusted ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.3f, 1.0f),
                                       "  player %u%s flight: %s, %d impossible moves (last: %s)", unsigned(f.owner),
                                       f.bot ? " (bot)" : "", f.trusted ? "trusted" : "NOT TRUSTED", f.violations, f.last.c_str());
        }
    }
    if (ImGui::Button("Leave")) leave(scene);
}

} // namespace game
