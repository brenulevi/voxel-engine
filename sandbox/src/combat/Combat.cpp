#include "combat/Combat.h"
#include "voxel/core/Log.h"
#include "voxel/world/Material.h"
#include "voxel/world/Scene.h"
#include "voxel/world/TerrainMap.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace game {
using namespace voxel;

namespace {
constexpr float kPi = 3.14159265f;
constexpr glm::vec3 kUp(0.0f, 1.0f, 0.0f);
glm::vec3 linearColor(glm::u8vec4 c) { return glm::pow(glm::vec3(c) / 255.0f, glm::vec3(2.2f)); }
glm::vec3 levelDir(glm::vec3 d) {
    d.y = 0.0f;
    const float l = glm::length(d);
    return l > 1e-4f ? d / l : glm::vec3(0, 0, -1);
}
} // namespace

// An airplane in the fight: the player's, a bot, or someone else's (multiplayer).
struct Combat::Plane {
    enum class Kind { Player, Bot, Remote };
    int id = 0;
    VoxelObject* object = nullptr;
    Kind kind = Kind::Remote;
    int team = 0; // 0: the humans, 1: the bots
    std::string label;
    Bot* bot = nullptr;
    size_t fullSolid = 0;
    glm::vec3 velocity{0.0f}, accel{0.0f};
    bool tracked = false;
    float health = 1.0f; // how far from being downed: 1 intact, 0 out of the fight
    bool downed = false, crashed = false;
    float downedAt = 0.0f;
    float lastHit = -1e9f, lastHitByPlayer = -1e9f;
    float hitFlash = 0.0f;
    bool seen = false;
    bool remoteTrigger = false;
    Guns cosmeticGuns; // a remote airplane's guns, for its tracers
    float smoke = 0.0f, flames = 0.0f; // particles owed (fractional)
    // What is left of its vital parts (voxels in each part's box, see AirplaneSpec).
    uint32_t version = ~0u; // object content version they were counted for
    std::vector<int> partFull; // per AirplaneSpec::surfaces, when first seen
    int engineFull = 0;
    float wing = 1.0f, tail = 1.0f, engine = 1.0f;
    // Fire (only on airplanes flown here: their owner burns them and tells the others).
    bool burning = false, fireByPlayer = false;
    glm::vec3 fireLocal{0.0f}; // in its grid
    float fireStart = 0.0f, nextBurn = 0.0f;
    float fireDamage = 0.0f; // 1: burned long enough to bring it down
};

namespace {
int countSolid(const VoxelObject& o, glm::ivec3 lo, glm::ivec3 hi) {
    lo = glm::max(lo, glm::ivec3(0));
    hi = glm::min(hi, o.dims());
    int n = 0;
    for (int z = lo.z; z < hi.z; ++z)
        for (int y = lo.y; y < hi.y; ++y)
            for (int x = lo.x; x < hi.x; ++x) n += o.get({x, y, z}) != 0;
    return n;
}
} // namespace

struct Combat::Bot {
    int number = 0;
    std::string name;
    uint32_t serial = 0;
    std::unique_ptr<Airplane> airplane;
    VoxelObject* object = nullptr;
    BotBrain brain;
    MouseAimPilot pilot;
    Guns guns;
    NavLights lights;
    BotOrders orders;
    int targetId = -1;
    float retargetAt = 0.0f;
    bool crashed = false;
    float removeAt = -1.0f;
};

Combat::Combat() = default;
Combat::~Combat() = default;

float Combat::random() {
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return float(m_rng & 0xFFFFFF) / float(0xFFFFFF);
}

float Combat::groundAt(const World& w, float x, float z) const { return w.map ? Effects::floorAt(w.map, x, z) : 0.0f; }

const AirplaneSpec& Combat::trainerSpec() {
    if (!m_trainerSpec) {
        AirplaneModel m = buildTrainerAirplane();
        m_trainerSpec = std::make_unique<AirplaneSpec>(m.spec);
        // An intact one's voxels, per vital part (remote airplanes may come already damaged).
        m_trainerFull.solid = m.object.solidCount();
        for (const AeroSurface& s : m.spec.surfaces) m_trainerFull.parts.push_back(countSolid(m.object, s.voxelMin, s.voxelMax));
        m_trainerFull.engine = countSolid(m.object, m.spec.engineMin, m.spec.engineMax);
    }
    return *m_trainerSpec;
}

const AirplaneSpec& Combat::specOf(const Plane& p) {
    if (p.kind == Plane::Kind::Player && m_playerAirplane) return m_playerAirplane->spec();
    if (p.bot) return p.bot->airplane->spec();
    return trainerSpec(); // everyone flies the trainer
}

Combat::Plane* Combat::find(const VoxelObject* o) {
    for (auto& p : m_planes)
        if (p->object == o) return p.get();
    return nullptr;
}
Combat::Plane* Combat::findId(int id) {
    for (auto& p : m_planes)
        if (p->id == id) return p.get();
    return nullptr;
}
const Combat::Plane* Combat::findId(int id) const {
    for (const auto& p : m_planes)
        if (p->id == id) return p.get();
    return nullptr;
}

bool Combat::hostile(const Plane& a, const Plane& b) const {
    if (a.id == b.id) return false;
    return settings.botsFightEachOther || a.team != b.team;
}

void Combat::message(const std::string& text) {
    m_message = text;
    m_messageTime = m_time;
}

// --- Each fixed step ---------------------------------------------------------------------------

void Combat::beforePhysics(const World& w, VoxelObject* player, Airplane* playerAirplane, float dt) {
    m_time += dt;
    m_scene = &w.scene;
    m_map = w.map;
    m_particles = &w.particles;
    m_multiplayer = w.multiplayer;
    m_fireAuthority = !w.multiplayer || w.multiplayer->fireAuthority();
    m_player = player && w.scene.contains(player) ? player : nullptr;
    m_playerAirplane = m_player ? playerAirplane : nullptr;
    for (auto& b : m_bots) {
        if (b->object && !w.scene.contains(b->object)) b->object = nullptr; // gone (fell out of the world)
        if (b->object) flyBot(w, *b, dt);
    }
}

void Combat::flyBot(const World& w, Bot& bot, float dt) {
    VoxelObject& o = *bot.object;
    if (o.physicsBody == kInvalidBody) return;
    auto& ph = w.scene.physics();
    Plane* self = find(&o);
    auto floor = [&](float x, float z) { return groundAt(w, x, z); };
    auto terrain = [&](float x, float z) { return w.map ? w.map->height(x, z) : 0.0f; };
    AirplaneControls& c = bot.airplane->controls;
    if (self && self->downed) {
        // Out of the fight: the pilot has let go (or is gone). It falls the way its damage takes it.
        c.pitch = c.roll = c.yaw = 0.0f;
        c.throttle = 0.0f;
        bot.guns.trigger = false;
        bot.orders = {};
        bot.airplane->fixedUpdate(w.scene, o, dt, terrain);
        return;
    }
    const glm::vec3 nose = o.rotation * glm::vec3(0, 0, -1);

    // Target: the best hostile airplane in the air within 6 km (in front and near is better); kept
    // unless a much better one comes along.
    Plane* target = findId(bot.targetId);
    if (self && (m_time >= bot.retargetAt || !target || target->downed)) {
        Plane* best = nullptr;
        float bestScore = 1e30f;
        for (auto& up : m_planes) {
            Plane& p = *up;
            if (&p == self || p.downed || !hostile(*self, p)) continue;
            const glm::vec3 pos = p.object->position;
            const bool airborne = pos.y - terrain(pos.x, pos.z) > 25.0f || glm::length(p.velocity) > 35.0f;
            if (!airborne) continue; // no strafing airplanes on the runway
            const glm::vec3 to = pos - o.position;
            const float d = glm::length(to);
            if (d > 6000.0f) continue;
            const float off = std::acos(std::clamp(glm::dot(nose, to / std::max(d, 1.0f)), -1.0f, 1.0f));
            const float score = d * (1.0f + off / kPi) * (p.id == bot.targetId ? 0.7f : 1.0f);
            if (score < bestScore) bestScore = score, best = &p;
        }
        bot.targetId = best ? best->id : -1;
        bot.retargetAt = m_time + 1.0f + random();
        target = best;
    }
    // Threat: the nearest hostile behind it within a kilometer (the brain checks whether it aims).
    Plane* threat = nullptr;
    if (self) {
        float nearest = 1000.0f;
        for (auto& up : m_planes) {
            Plane& p = *up;
            if (&p == self || p.downed || !hostile(*self, p)) continue;
            const glm::vec3 to = p.object->position - o.position;
            const float d = glm::length(to);
            if (d < nearest && glm::dot(to, nose) < 0.0f) nearest = d, threat = &p;
        }
    }
    auto view = [](const Plane& p) {
        BotContact v;
        v.position = p.object->position;
        v.velocity = p.velocity;
        v.acceleration = p.accel;
        v.rotation = p.object->rotation;
        return v;
    };
    std::optional<BotContact> tv, th;
    if (target && !settings.botsPassive) tv = view(*target);
    if (threat && !settings.botsPassive) th = view(*threat);

    BotSelf me;
    me.position = o.position;
    me.velocity = ph.linearVelocity(o.physicsBody);
    me.rotation = o.rotation;
    me.heightAboveGround = o.position.y - floor(o.position.x, o.position.z);
    BotBrain::Settings& bs = bot.brain.settings;
    bs.skill = settings.botSkill;
    bs.gunRange = settings.effectiveRange * 0.9f;
    bs.useAcceleration = settings.leadUsesAcceleration;
    bot.orders = bot.brain.think(me, tv ? &*tv : nullptr, th ? &*th : nullptr, settings.gun, floor, dt);

    MouseAimPilot::State st;
    st.rotation = o.rotation;
    st.angularVelocity = glm::inverse(o.rotation) * ph.angularVelocity(o.physicsBody);
    st.velocity = me.velocity;
    const glm::vec3 aim = bot.orders.aim;
    if (!std::isfinite(aim.x + aim.y + aim.z) || glm::dot(aim, aim) < 1e-6f) bot.orders.aim = nose; // never feed the pilot garbage
    const AirplaneControls stick = bot.pilot.fly(st, bot.orders.aim, dt);
    c.pitch = stick.pitch;
    c.roll = stick.roll;
    c.yaw = stick.yaw;
    c.throttle = bot.orders.throttle;
    c.flaps = 0.0f;
    c.brakes = false;
    bot.guns.trigger = bot.orders.trigger;
    bot.airplane->fixedUpdate(w.scene, o, dt, terrain);
}

void Combat::afterPhysics(const World& w, float dt) {
    m_scene = &w.scene;
    m_map = w.map;
    m_particles = &w.particles;
    m_multiplayer = w.multiplayer;
    m_fireAuthority = !w.multiplayer || w.multiplayer->fireAuthority();
    refreshPlanes(w, dt);
    fireGuns(w, dt);
    flyBullets(w, dt);
    burn(w, dt);
    judgeDowned(w);
    botLifecycle(w, dt);
    autoTarget();
    solvePlayerLead(w);
}

void Combat::refreshPlanes(const World& w, float dt) {
    for (auto& p : m_planes) p->seen = false;
    auto touch = [&](VoxelObject* o, Plane::Kind kind, int team, const std::string& label, Bot* bot) -> Plane& {
        Plane* p = find(o);
        // A new airplane where an old one was (same memory): start over.
        if (p && (p->kind != kind || o->solidCount() > p->fullSolid)) {
            std::erase_if(m_planes, [&](const auto& q) { return q.get() == p; });
            p = nullptr;
        }
        if (!p) {
            auto np = std::make_unique<Plane>();
            np->id = m_nextId++;
            np->object = o;
            np->kind = kind;
            np->fullSolid = o->solidCount();
            if (kind == Plane::Kind::Remote) {
                // Someone else's airplane may come already damaged (we joined late): count from an
                // intact one (everyone flies the trainer).
                trainerSpec();
                np->fullSolid = m_trainerFull.solid;
                np->partFull = m_trainerFull.parts;
                np->engineFull = m_trainerFull.engine;
            }
            p = np.get();
            m_planes.push_back(std::move(np));
        }
        p->seen = true;
        p->team = team;
        p->label = label;
        p->bot = bot;
        return *p;
    };
    m_playerId = -1;
    if (m_player && w.scene.contains(m_player)) m_playerId = touch(m_player, Plane::Kind::Player, 0, "YOU", nullptr).id;
    for (auto& b : m_bots)
        if (b->object) touch(b->object, Plane::Kind::Bot, 1, b->name, b.get());
    if (w.multiplayer)
        for (const auto& r : w.multiplayer->remotePlanes()) {
            const std::string who = "P" + std::to_string(r.owner);
            Plane& p = touch(r.object, Plane::Kind::Remote, r.bot ? 1 : 0, r.bot ? "BOT " + who : who, nullptr);
            p.remoteTrigger = r.trigger;
        }
    // Fires are the host's (a client draws what it says, on every airplane, its own too).
    if (!m_fireAuthority && w.multiplayer)
        for (auto& p : m_planes) {
            glm::vec3 at(0.0f);
            const bool burning = w.multiplayer->fireOf(p->object, at);
            if (burning && !p->burning) p->fireStart = m_time;
            p->burning = burning;
            if (burning) p->fireLocal = at;
        }
    // Airplanes that are gone: shot to pieces, crashed and cleared, or their player left.
    for (auto it = m_planes.begin(); it != m_planes.end();) {
        Plane& p = **it;
        if (p.seen) {
            ++it;
            continue;
        }
        if (!p.downed && p.kind != Plane::Kind::Player && m_time - p.lastHitByPlayer < 10.0f) {
            ++m_kills;
            message("SPLASH");
        }
        if (m_targetId == p.id) m_targetId = -1;
        it = m_planes.erase(it);
    }

    // Motion (from the step just taken) and damage.
    auto margin = [](float left, float down) { return (left - down) / (1.0f - down); };
    for (auto& up : m_planes) {
        Plane& p = *up;
        const VoxelObject& o = *p.object;
        if (dt > 0.0f) {
            const glm::vec3 moved = o.position - o.prevPosition;
            const glm::vec3 v = moved / dt;
            if (!p.tracked || glm::length(moved) > 400.0f * dt + 20.0f) { // first sight, or a teleport
                p.velocity = v;
                p.accel = glm::vec3(0.0f);
                p.tracked = true;
            } else {
                p.accel += ((v - p.velocity) / dt - p.accel) * std::min(1.0f, dt * 5.0f);
                p.velocity = v;
            }
        }
        p.hitFlash = std::max(0.0f, p.hitFlash - dt * 2.0f);
        // Vital parts, counted again when its voxels changed.
        if (o.contentVersion() != p.version) {
            p.version = o.contentVersion();
            const AirplaneSpec& spec = specOf(p);
            if (p.partFull.size() != spec.surfaces.size()) {
                p.partFull.clear();
                for (const AeroSurface& s : spec.surfaces) p.partFull.push_back(countSolid(o, s.voxelMin, s.voxelMax));
                p.engineFull = countSolid(o, spec.engineMin, spec.engineMax);
            }
            p.wing = p.tail = 1.0f;
            for (size_t i = 0; i < spec.surfaces.size(); ++i) {
                const AeroSurface& s = spec.surfaces[i];
                const float left = p.partFull[i] ? float(countSolid(o, s.voxelMin, s.voxelMax)) / float(p.partFull[i]) : 1.0f;
                if (s.control == AeroSurface::Control::Roll || s.control == AeroSurface::Control::Flap) p.wing = std::min(p.wing, left);
                else p.tail = std::min(p.tail, left); // stabilizer, fin
            }
            p.engine = p.engineFull ? float(countSolid(o, spec.engineMin, spec.engineMax)) / float(p.engineFull) : 1.0f;
        }
        const float solid = p.fullSolid ? float(o.solidCount()) / float(p.fullSolid) : 1.0f;
        float h = margin(solid, settings.downedStructure);
        h = std::min(h, margin(p.wing, settings.downedWing));
        h = std::min(h, margin(p.tail, settings.downedTail));
        h = std::min(h, margin(p.engine, settings.downedEngine));
        if (p.burning) p.fireDamage += dt / std::max(settings.burnTime, 0.1f); // what the fire has done stays done
        h = std::min(h, 1.0f - p.fireDamage);
        p.health = std::clamp(h, 0.0f, 1.0f);
    }
}

// Fires burn on (the host's game, or offline): every airplane, whoever flies it; the burning goes to
// everyone (its owner too) as hits.
void Combat::burn(const World& w, float dt) {
    if (!m_fireAuthority) return;
    for (auto& up : m_planes) {
        Plane& p = *up;
        if (!p.burning) continue;
        // Fires mostly go out after a while (the fuel in that tank is gone, the slipstream blows it out).
        if (!p.downed && m_time - p.fireStart > 4.0f && random() < 0.06f * dt) {
            p.burning = false;
            if (w.multiplayer) w.multiplayer->setFire(p.object, false, p.fireLocal);
            log::info("Combat: the fire on ", p.label, " went out");
            continue;
        }
        if (m_time < p.nextBurn) continue;
        p.nextBurn = m_time + 0.5f;
        const glm::vec3 spot = p.fireLocal + glm::vec3(random() - 0.5f, random() - 0.5f, random() - 0.5f) * 4.0f;
        damage(p, spot, 0.2f, 0.9f, glm::vec3(0.0f), 0.0f, -1, false);
        if (w.multiplayer) w.multiplayer->fireHit(p.object, spot, 0.2f, 0.9f);
    }
}

double Combat::roundClock(const World& w) const {
    return w.multiplayer && w.multiplayer->online() ? w.multiplayer->simTime() : double(m_time);
}

// Rounds just fired: where they came from (a client's hits are checked against it).
void Combat::stampRounds(const World& w, size_t first) {
    const double now = roundClock(w);
    for (size_t i = first; i < m_bullets.size(); ++i) {
        Bullet& b = m_bullets[i];
        b.round = ++m_roundCount;
        b.fireTime = now - b.stepTime; // (it left stepTime before the end of this step)
        b.firePos = b.position;
        b.fireVel = b.velocity;
    }
}

void Combat::fireGuns(const World& w, float dt) {
    auto& ph = w.scene.physics();
    // The player's.
    if (m_player && m_playerAirplane && m_player->physicsBody != kInvalidBody) {
        const auto& mounts = m_playerAirplane->spec().gunMounts;
        if (m_playerGunsFor != m_player) { // a new airplane: full ammunition
            m_playerGuns.reload(settings.gun, mounts.size());
            m_playerGunsFor = m_player;
        }
        m_playerGuns.infiniteAmmo = settings.infiniteAmmo;
        m_playerGuns.trigger = playerTrigger;
        const int before = m_playerGuns.fired();
        const size_t first = m_bullets.size();
        m_playerGuns.update(settings.gun, mounts, m_player->position, m_player->rotation, ph.linearVelocity(m_player->physicsBody),
                            ph.angularVelocity(m_player->physicsBody), dt, m_bullets, m_player, m_playerId);
        stampRounds(w, first);
        m_roundsFired += m_playerGuns.fired() - before;
    } else {
        m_playerGuns.trigger = false;
    }
    // The bots'. They rearm when they run dry (and keep the fight going).
    for (auto& b : m_bots) {
        if (!b->object || b->object->physicsBody == kInvalidBody) continue;
        const auto& mounts = b->airplane->spec().gunMounts;
        if (b->guns.ammo() == 0 && !b->guns.trigger) b->guns.reload(settings.gun, mounts.size());
        const Plane* p = find(b->object);
        const size_t first = m_bullets.size();
        b->guns.update(settings.gun, mounts, b->object->position, b->object->rotation, ph.linearVelocity(b->object->physicsBody),
                       ph.angularVelocity(b->object->physicsBody), dt, m_bullets, b->object, p ? p->id : -1);
        stampRounds(w, first);
    }
    // Others' (multiplayer): their tracers, for the look. Their own game decides what they hit.
    for (auto& up : m_planes) {
        Plane& p = *up;
        if (p.kind != Plane::Kind::Remote) continue;
        p.cosmeticGuns.infiniteAmmo = true;
        p.cosmeticGuns.trigger = p.remoteTrigger;
        p.cosmeticGuns.update(settings.gun, trainerSpec().gunMounts, p.object->position, p.object->rotation, p.velocity,
                              glm::vec3(0.0f), dt, m_bullets, p.object, p.id, true);
    }
}

void Combat::flyBullets(const World& w, float dt) {
    if (m_bullets.empty()) return;
    const BulletSpec& round = settings.gun.round;
    // Each airplane's motion over the step, to test the rounds in its own frame: a round and a target
    // closing at 1000 m/s move 17 m per step, so testing against where the target is at the end of
    // the step would let rounds pass through it.
    struct Frame {
        Plane* plane;
        glm::mat4 rel;     // where things were at the start of the step relative to it -> now
        glm::vec3 center;
        float radius;
    };
    std::vector<Frame> frames;
    frames.reserve(m_planes.size());
    for (auto& up : m_planes) {
        const VoxelObject& o = *up->object;
        const glm::mat4 prev = VoxelObject::makeLocalToWorld(o.prevPosition, o.prevRotation, o.voxelSize(), o.dims());
        frames.push_back({up.get(), o.localToWorld() * glm::inverse(prev), o.position, 0.5f * glm::length(o.worldSize()) + 0.5f});
    }

    for (size_t i = 0; i < m_bullets.size();) {
        Bullet& b = m_bullets[i];
        const float h = b.stepTime;
        b.stepTime = dt;
        const glm::vec3 p0 = b.position;
        ballistics::step(round, b.position, b.velocity, h);
        b.age += h;
        b.prevPosition = p0;
        const glm::vec3 p1 = b.position;
        const glm::vec3 seg = p1 - p0;
        const float len = glm::length(seg);
        bool remove = b.age > round.maxLife || glm::length(b.velocity) < round.minSpeed;
        if (len < 1e-4f) {
            if (remove) {
                m_bullets[i] = m_bullets.back();
                m_bullets.pop_back();
            } else {
                ++i;
            }
            continue;
        }
        const glm::vec3 dir = seg / len;

        // Airplanes.
        float bestT = 2.0f;
        Frame* bestFrame = nullptr;
        VoxelHit bestHit{};
        glm::vec3 bestDir = dir; // the round's way through the target, in its frame
        for (Frame& f : frames) {
            if (f.plane->object == b.shooter) continue;
            const glm::vec3 q0 = glm::vec3(f.rel * glm::vec4(p0, 1.0f));
            const glm::vec3 s = p1 - q0;
            const float l2 = glm::dot(s, s);
            if (l2 < 1e-8f) continue;
            const float t = std::clamp(glm::dot(f.center - q0, s) / l2, 0.0f, 1.0f);
            if (glm::distance(q0 + s * t, f.center) > f.radius) continue;
            const float l = std::sqrt(l2);
            if (auto hit = f.plane->object->raycast(q0, s / l, l); hit && hit->distance / l < bestT) {
                bestT = hit->distance / l;
                bestFrame = &f;
                bestHit = *hit;
                bestDir = s / l;
            }
        }
        // The ground or the water.
        float groundT = 2.0f;
        glm::vec3 groundPoint(0.0f);
        const float floor1 = groundAt(w, p1.x, p1.z);
        if (p1.y < floor1) {
            float lo = 0.0f, hi = 1.0f;
            for (int k = 0; k < 10; ++k) {
                const float mid = 0.5f * (lo + hi);
                const glm::vec3 q = p0 + seg * mid;
                (q.y < groundAt(w, q.x, q.z) ? hi : lo) = mid;
            }
            groundT = hi;
            groundPoint = p0 + seg * hi;
        }
        // Things standing on the ground (buildings, crates, terrain voxels) when the round is low.
        // (Bounding spheres first: there are hundreds of terrain tiles, and a voxel raycast starts
        // with a matrix inverse.)
        float objectT = 2.0f;
        std::optional<SceneHit> objectHit;
        if (std::min(p0.y, p1.y) - floor1 < 40.0f) {
            const glm::vec3 mid = (p0 + p1) * 0.5f;
            for (const auto& up : w.scene.objects()) {
                VoxelObject* o = up.get();
                if (o == b.shooter) continue;
                const float reach = 0.5f * (len + glm::length(o->worldSize()));
                if (glm::dot(o->position - mid, o->position - mid) > reach * reach || find(o)) continue;
                if (auto hit = o->raycast(p0, dir, len); hit && hit->distance / len < objectT) {
                    objectT = hit->distance / len;
                    objectHit = SceneHit{o, *hit};
                }
            }
        }

        if (bestFrame && bestT <= groundT && bestT <= objectT) {
            Plane& target = *bestFrame->plane;
            if (!b.cosmetic) {
                // Damage: a small blast at each voxel the round meets on its way through, weaker as
                // the round slows down (its energy), until its penetration is used up.
                const GunSpec& g = settings.gun;
                const float speed = glm::length(b.velocity - target.velocity);
                const float energy = (speed * speed) / (round.muzzleVelocity * round.muzzleVelocity);
                const float e = std::clamp(std::sqrt(energy), 0.45f, 1.0f);
                const float strength = g.damageStrength * e;
                float budget = g.penetration * e;
                VoxelObject& o = *target.object;
                VoxelHit at = bestHit;
                // Multiplayer: the round's story for the host's check. A client makes holes in
                // someone else's airplane only once the host has said yes (the sparks show now).
                Multiplayer::Round info;
                info.id = b.round;
                info.fireTime = b.fireTime;
                info.firePos = b.firePos;
                info.fireVel = b.fireVel;
                info.hitTime = roundClock(w);
                const bool defer = w.multiplayer && w.multiplayer->deferHole(target.object);
                for (int hole = 0; hole < std::max(g.maxHoles, 1); ++hole) {
                    const float cost = 1.0f + 6.0f * materialInfo(o.materialAt(at.voxel)).hardness; // (before it's gone)
                    const glm::vec3 local = glm::vec3(at.voxel) + 0.5f;
                    if (defer) {
                        hitEffects(o, at.worldPos, {}, target.velocity);
                        target.lastHit = m_time;
                    } else {
                        damage(target, local, g.damageRadius, strength, bestDir, hole == 0 ? round.mass * speed : 0.0f, b.shooterId, true);
                    }
                    if (w.multiplayer) w.multiplayer->hit(target.object, b.shooter, local, g.damageRadius, strength, info);
                    budget -= cost;
                    if (budget <= 0.0f) break;
                    // On through the hole to whatever is next on its way: the far side, what's inside.
                    const glm::vec3 from = at.worldPos + bestDir * (g.damageRadius + o.voxelSize());
                    const auto next = o.raycast(from, bestDir, glm::length(o.worldSize()));
                    if (!next) break;
                    at = *next;
                }
                if (b.shooterId == m_playerId && m_playerId >= 0) {
                    ++m_hits;
                    target.lastHitByPlayer = m_time;
                    target.hitFlash = 1.0f;
                }
                if (target.id == m_playerId) ++m_hitsTaken;
                if (const Plane* s = findId(b.shooterId); s && s->kind == Plane::Kind::Bot) ++m_planeHitsByBots;
            }
            remove = true;
        } else if (objectHit && objectT <= groundT) {
            const VoxelObject& o = *objectHit->object;
            if (!b.cosmetic && o.terrainRole == VoxelObject::TerrainRole::None) {
                std::vector<VoxelObject::RemovedVoxel> gone;
                objectHit->object->carveSphere(objectHit->hit.worldPos + dir * (o.voxelSize() * 0.5f), 0.15f, 1.0f, &gone);
                hitEffects(o, objectHit->hit.worldPos, gone, glm::vec3(0.0f));
            } else {
                impactEffects(w, objectHit->hit.worldPos, dir, false);
            }
            remove = true;
        } else if (groundT <= 1.0f) {
            const bool water = w.map && w.map->waterLevel(groundPoint.x, groundPoint.z) > w.map->height(groundPoint.x, groundPoint.z) + 0.05f;
            impactEffects(w, groundPoint, dir, water);
            remove = true;
        }
        if (remove) {
            m_bullets[i] = m_bullets.back();
            m_bullets.pop_back();
        } else {
            ++i;
        }
    }
}

void Combat::damage(Plane& p, glm::vec3 localPoint, float radius, float strength, glm::vec3 dir, float impulse, int shooterId,
                    bool canIgnite) {
    VoxelObject& o = *p.object;
    const glm::vec3 world = glm::vec3(o.localToWorld() * glm::vec4(localPoint, 1.0f));
    std::vector<VoxelObject::RemovedVoxel> gone;
    o.carveSphere(world, radius, strength, &gone);
    hitEffects(o, world, gone, p.velocity);
    if (settings.logHits)
        log::info("Combat: hit ", p.label, " at voxel (", localPoint.x, ", ", localPoint.y, ", ", localPoint.z, "), ", gone.size(),
                  " voxels out, strength ", strength);
    if (m_scene && impulse > 0.0f && o.dynamic && !o.kinematic && o.physicsBody != kInvalidBody)
        m_scene->physics().addImpulse(o.physicsBody, dir * impulse, world);
    p.lastHit = m_time;

    // Fire: the engine, or a fuel tank (inner wing panels), torn open. Decided by the host's game (or
    // offline, ours) for every airplane, whoever flies it, and told to everyone.
    if (canIgnite && m_fireAuthority && !gone.empty() && !p.burning && !p.downed) {
        const AirplaneSpec& spec = specOf(p);
        const glm::ivec3 c = glm::ivec3(glm::floor(localPoint));
        auto inBox = [&](glm::ivec3 lo, glm::ivec3 hi) { return glm::all(glm::greaterThanEqual(c, lo - 1)) && glm::all(glm::lessThan(c, hi + 1)); };
        float chance = 0.0f;
        if (inBox(spec.engineMin, spec.engineMax)) chance = settings.engineFireChance;
        else
            for (const AeroSurface& s : spec.surfaces)
                if (s.control == AeroSurface::Control::Flap && inBox(s.voxelMin, s.voxelMax)) chance = settings.fuelFireChance;
        if (chance > 0.0f && random() < chance) {
            p.burning = true;
            p.fireLocal = localPoint;
            p.fireStart = m_time;
            p.nextBurn = m_time + 0.5f;
            p.fireByPlayer = shooterId >= 0 && shooterId == m_playerId;
            if (m_multiplayer) m_multiplayer->setFire(p.object, true, localPoint);
            log::info("Combat: ", p.label, " is on fire");
        }
    }
}

void Combat::applyHit(VoxelObject& target, glm::vec3 localPoint, float radius, float strength, bool quiet) {
    if (quiet) { // an old hit made again (late join, rebuilt copy): only the hole
        target.carveSphere(glm::vec3(target.localToWorld() * glm::vec4(localPoint, 1.0f)), radius, strength);
        return;
    }
    if (Plane* p = find(&target)) {
        damage(*p, localPoint, radius, strength, glm::vec3(0.0f), 0.0f, -1, true);
        if (p->id == m_playerId) ++m_hitsTaken;
        return;
    }
    const glm::vec3 world = glm::vec3(target.localToWorld() * glm::vec4(localPoint, 1.0f));
    std::vector<VoxelObject::RemovedVoxel> gone;
    target.carveSphere(world, radius, strength, &gone);
    hitEffects(target, world, gone, glm::vec3(0.0f));
}

void Combat::hitEffects(const VoxelObject& o, glm::vec3 world, const std::vector<VoxelObject::RemovedVoxel>& gone, glm::vec3 velocity) {
    if (!m_particles) return;
    ParticleBurst sparks;
    sparks.count = 6;
    sparks.position = world;
    sparks.velocity = velocity;
    sparks.velocitySpread = glm::vec3(4.0f);
    sparks.radialSpeed = 10.0f;
    sparks.color = {1.0f, 0.7f, 0.3f};
    sparks.colorJitter = 0.2f;
    sparks.size = 0.04f;
    sparks.sizeSpread = 0.02f;
    sparks.life = 0.25f;
    sparks.lifeSpread = 0.15f;
    sparks.gravity = 0.5f;
    sparks.drag = 2.0f;
    sparks.emissive = 8.0f;
    sparks.endSize = 0.3f;
    m_particles->emit(sparks);
    // Bits of what was hit, in its colors.
    const glm::mat4 toWorld = o.localToWorld();
    const Palette& pal = o.palette();
    for (size_t i = 0; i < std::min<size_t>(gone.size(), 8); ++i) {
        VoxelParticle d;
        d.position = glm::vec3(toWorld * glm::vec4(glm::vec3(gone[i].cell) + 0.5f, 1.0f));
        d.velocity = velocity + glm::vec3(random() - 0.5f, random() - 0.3f, random() - 0.5f) * 8.0f;
        d.size = o.voxelSize() * (0.7f + 0.5f * random());
        d.color = linearColor(pal.colors[gone[i].palette]);
        d.life = 1.5f + random();
        d.drag = 2.0f;
        d.endSize = 0.5f;
        d.bounce = 0.2f;
        m_particles->emit(d);
    }
}

void Combat::impactEffects(const World& w, glm::vec3 at, glm::vec3 dir, bool water) {
    ParticleBurst b;
    b.position = at + glm::vec3(0.0f, 0.05f, 0.0f);
    if (water) {
        b.count = 8;
        b.velocity = glm::vec3(0.0f, 7.0f, 0.0f) + levelDir(dir) * 1.5f;
        b.velocitySpread = glm::vec3(1.2f, 2.5f, 1.2f);
        b.color = {0.75f, 0.82f, 0.86f};
        b.size = 0.08f;
        b.sizeSpread = 0.03f;
        b.life = 0.9f;
        b.lifeSpread = 0.3f;
        b.gravity = 1.0f;
        b.drag = 0.5f;
    } else {
        b.count = 6;
        b.velocity = glm::vec3(0.0f, 2.5f, 0.0f) + levelDir(dir) * 2.0f;
        b.velocitySpread = glm::vec3(1.5f);
        b.color = {0.32f, 0.27f, 0.2f};
        b.colorJitter = 0.15f;
        b.size = 0.14f;
        b.sizeSpread = 0.05f;
        b.life = 1.2f;
        b.lifeSpread = 0.5f;
        b.gravity = 0.25f;
        b.drag = 1.5f;
        b.endSize = 2.0f;
    }
    w.particles.emit(b);
}

void Combat::judgeDowned(const World&) {
    for (auto& up : m_planes) {
        Plane& p = *up;
        if (p.downed || (p.health > 0.0f && !p.crashed)) continue;
        p.downed = true;
        p.downedAt = m_time;
        const bool shot = m_time - p.lastHit < 15.0f || p.burning;
        if (p.id == m_playerId) {
            if (shot) message("SHOT DOWN");
        } else if (m_time - p.lastHitByPlayer < 15.0f || (p.burning && p.fireByPlayer)) {
            ++m_kills;
            message("SPLASH");
        }
        log::info("Combat: ", p.label, p.crashed ? " crashed" : " is out of the fight", shot ? " (shot)" : "");
        if (p.bot) {
            if (settings.botsRespawn) m_respawnAt = std::max(m_respawnAt, m_time + settings.respawnDelay);
            else settings.bots = std::max(0, settings.bots - 1); // no replacement
        }
    }
}

void Combat::playerCrashed() {
    if (Plane* p = findId(m_playerId)) p->crashed = true;
}

void Combat::botLifecycle(const World& w, float dt) {
    (void)dt;
    // Wrecks go some seconds after they crash (or long after they were downed, if they glide on).
    for (auto it = m_bots.begin(); it != m_bots.end();) {
        Bot& b = **it;
        bool gone = !b.object || !w.scene.contains(b.object);
        const Plane* p = gone ? nullptr : find(b.object);
        if (p && p->downed && b.removeAt < 0.0f) b.removeAt = m_time + 40.0f;
        if (b.crashed && (b.removeAt < 0.0f || b.removeAt > m_time + 6.0f)) b.removeAt = m_time + 6.0f;
        if (!gone && b.removeAt >= 0.0f && m_time >= b.removeAt) {
            std::erase_if(m_planes, [&](const auto& q) { return q->object == b.object; }); // no kill for a cleanup
            w.scene.remove(b.object);
            gone = true;
        }
        if (gone) {
            if (settings.botsRespawn) m_respawnAt = std::max(m_respawnAt, m_time + 1.0f);
            it = m_bots.erase(it);
        } else {
            ++it;
        }
    }
    // Keep the wanted number in the fight.
    int active = 0;
    for (const auto& b : m_bots) {
        const Plane* p = b->object ? find(b->object) : nullptr;
        if (!p || !p->downed) ++active;
    }
    if (active > settings.bots) { // the slider went down: the newest ones go
        for (auto it = m_bots.end(); it != m_bots.begin() && active > settings.bots;) {
            --it;
            Bot& b = **it;
            const Plane* p = b.object ? find(b.object) : nullptr;
            if (p && p->downed) continue;
            if (b.object) {
                std::erase_if(m_planes, [&](const auto& q) { return q->object == b.object; });
                w.scene.remove(b.object);
            }
            it = m_bots.erase(it);
            --active;
        }
    } else if (active < settings.bots && m_time >= m_respawnAt && int(m_bots.size()) < settings.bots + 4) {
        if (spawnBot()) m_respawnAt = m_time + 1.5f; // one at a time
    }
}

bool Combat::spawnBot() {
    if (!m_scene || !m_player) return false;
    const glm::vec3 c = m_player->position;
    const float a = random() * 2.0f * kPi;
    glm::vec3 pos = c + glm::vec3(std::sin(a), 0.0f, -std::cos(a)) * settings.spawnDistance * (0.8f + 0.4f * random());
    if (m_map) { // stay over the map
        const glm::vec2 half = m_map->size() * 0.5f - 800.0f;
        pos.x = std::clamp(pos.x, -half.x, half.x);
        pos.z = std::clamp(pos.z, -half.y, half.y);
    }
    const float ground = m_map ? Effects::floorAt(m_map, pos.x, pos.z) : 0.0f;
    pos.y = std::max(c.y + (random() - 0.3f) * 300.0f, ground + settings.spawnHeight);
    // Roughly towards the player.
    const glm::vec3 to = levelDir(c - pos);
    const float turn = (random() - 0.5f) * kPi * 0.5f;
    const glm::vec3 heading = glm::angleAxis(turn, kUp) * to;
    const glm::quat rot = glm::quatLookAt(heading, kUp);

    auto bot = std::make_unique<Bot>();
    bot->number = m_nextBot++;
    bot->serial = m_nextSerial++;
    bot->name = "BOT " + std::to_string(bot->number);
    AirplaneModel model = buildTrainerAirplane();
    model.object.name = "bot " + std::to_string(bot->number);
    // Olive drab with yellow trim: easy to tell from the player's white airplane.
    Palette pal = model.object.palette();
    const uint8_t skin = 1, stripe = 2, control = 9, tip = 10;
    pal.set(skin, {104, 110, 74, 255}, pal.materials[skin]);
    pal.set(control, {96, 102, 68, 255}, pal.materials[control]);
    pal.set(stripe, {226, 182, 40, 255}, pal.materials[stripe]);
    pal.set(tip, {226, 182, 40, 255}, pal.materials[tip]);
    model.object.setPalette(pal);
    model.object.position = pos;
    model.object.rotation = rot;
    const float speed = 65.0f;
    bot->airplane = std::make_unique<Airplane>(model.spec);
    bot->object = &m_scene->add(std::move(model.object), BodyType::Dynamic, rot * glm::vec3(0, 0, -speed));
    bot->airplane->attach(*m_scene, *bot->object);
    bot->airplane->controls.throttle = 0.85f;
    Bot* raw = bot.get();
    bot->airplane->onCrash = [this, raw](glm::vec3 at, float radius, float strength) {
        raw->crashed = true;
        if (Plane* p = find(raw->object)) p->crashed = true;
        if (onBotCrash) onBotCrash(at, radius, strength);
    };
    bot->lights = NavLights::fromObject(*bot->object);
    bot->guns.reload(settings.gun, bot->airplane->spec().gunMounts.size());
    bot->brain.seed(0x51ED270Bu * uint32_t(bot->number) + 17u);
    bot->brain.settings.patrolHeight = settings.spawnHeight;
    log::info("Combat: ", bot->name, " at (", pos.x, ", ", pos.y, ", ", pos.z, ")");
    m_bots.push_back(std::move(bot));
    return true;
}

std::vector<Combat::BotStatus> Combat::botStatus() const {
    std::vector<BotStatus> out;
    for (const auto& b : m_bots) {
        BotStatus s;
        s.name = b->name;
        s.mode = BotBrain::modeName(b->orders.mode);
        s.firing = b->orders.trigger;
        s.ammo = b->guns.ammo();
        s.telemetry = b->airplane->telemetry();
        s.inputs = b->airplane->lastInputs();
        s.aim = b->orders.aim;
        const Plane* p = nullptr;
        for (const auto& q : m_planes)
            if (q->object == b->object) p = q.get();
        if (p) {
            s.position = p->object->position;
            s.speed = glm::length(p->velocity);
            s.health = p->health;
            s.downed = p->downed;
            if (p->downed) s.mode = "downed";
        }
        if (const Plane* t = findId(b->targetId)) s.target = t->label;
        out.push_back(s);
    }
    return out;
}

int Combat::downedBots() const {
    int n = 0;
    for (const auto& p : m_planes)
        if (p->kind == Plane::Kind::Bot && p->downed) ++n;
    return n;
}

void Combat::removeBots() {
    for (auto& b : m_bots)
        if (b->object && m_scene && m_scene->contains(b->object)) {
            std::erase_if(m_planes, [&](const auto& q) { return q->object == b->object; });
            m_scene->remove(b->object);
        }
    m_bots.clear();
}

void Combat::sceneCleared() {
    m_bots.clear(); // their airplanes went with the scene
    m_planes.clear();
    m_bullets.clear();
    m_player = nullptr;
    m_playerAirplane = nullptr;
    m_playerGunsFor = nullptr;
    m_targetId = -1;
    m_lead = {};
    m_respawnAt = m_time + 2.0f;
}

// --- Targets and the sight ---------------------------------------------------------------------

bool Combat::targetAt(glm::vec3 eye, glm::vec3 viewDir) {
    if (!m_player) return false;
    viewDir = glm::normalize(viewDir);
    // Every airplane within the lock cone (or its own size, ~12 m, when that is wider: up close),
    // nearest the aim first, distance counting a little.
    struct Candidate {
        int id;
        float score;
    };
    std::vector<Candidate> in;
    for (const auto& p : m_planes) {
        if (p->id == m_playerId || p->downed) continue;
        const glm::vec3 to = p->object->position - eye;
        const float d = glm::length(to);
        if (d < 1.0f || d > settings.lockRange) continue;
        const float off = std::acos(std::clamp(glm::dot(viewDir, to / d), -1.0f, 1.0f));
        const float reach = std::max(std::atan(12.0f / d), glm::radians(settings.lockCone));
        if (off <= reach) in.push_back({p->id, off + d / 20000.0f});
    }
    if (in.empty()) return false; // nothing there: keep the target we have
    std::sort(in.begin(), in.end(), [](const Candidate& a, const Candidate& b) { return a.score < b.score; });
    // Locking again with the target already the best: the next one (cycles through them).
    size_t pick = 0;
    for (size_t i = 0; i < in.size(); ++i)
        if (in[i].id == m_targetId) pick = (i + 1) % in.size();
    m_targetId = in[pick].id;
    return true;
}

void Combat::autoTarget() {
    const Plane* t = findId(m_targetId);
    if (t && t->downed && m_time - t->downedAt > 4.0f) t = nullptr; // watched it go down
    if (!t) m_targetId = -1;
    if (!settings.autoTarget || m_targetId >= 0 || !m_player) return;
    // Nothing picked: the airplane nearest the nose (angle, with distance counting a little).
    const glm::vec3 nose = m_player->rotation * glm::vec3(0, 0, -1);
    const Plane* best = nullptr;
    float bestScore = 1e30f;
    for (const auto& p : m_planes) {
        if (p->id == m_playerId || p->downed) continue;
        const glm::vec3 to = p->object->position - m_player->position;
        const float d = glm::length(to);
        if (d < 1.0f || d > 5000.0f) continue;
        const float off = std::acos(std::clamp(glm::dot(nose, to / d), -1.0f, 1.0f));
        const float score = off + d / 4000.0f;
        if (score < bestScore) bestScore = score, best = p.get();
    }
    if (best) m_targetId = best->id;
}

void Combat::solvePlayerLead(const World& w) {
    m_lead = {};
    const Plane* t = findId(m_targetId);
    if (!t || !m_player || m_player->physicsBody == kInvalidBody) return;
    ballistics::LeadInput in;
    in.origin = m_player->position;
    in.shooterVelocity = w.scene.physics().linearVelocity(m_player->physicsBody);
    in.targetPos = t->object->position;
    in.targetVel = t->velocity;
    in.targetAccel = settings.leadUsesAcceleration ? t->accel : glm::vec3(0.0f);
    in.maxTime = 3.0f;
    if (glm::distance(in.origin, in.targetPos) > settings.leadMaxRange) return;
    m_lead = ballistics::solveLead(settings.gun.round, in);
}

CombatHud Combat::hud(float alpha) const {
    CombatHud h;
    h.kills = m_kills;
    h.effectiveRange = settings.effectiveRange;
    h.message = m_message;
    h.messageAge = m_time - m_messageTime;
    if (!m_player) return h;
    h.armed = m_playerAirplane && !m_playerAirplane->spec().gunMounts.empty();
    h.ammo = m_playerGuns.ammo();
    h.ammoMax = m_playerGuns.ammoMax();
    h.firing = m_playerGuns.trigger && (h.ammo > 0 || settings.infiniteAmmo);
    auto at = [alpha](const VoxelObject& o) { return glm::mix(o.prevPosition, o.position, alpha); };
    const glm::vec3 me = at(*m_player);
    const Plane* mine = findId(m_playerId);
    for (const auto& p : m_planes) {
        if (p->id == m_playerId) continue;
        const glm::vec3 pos = at(*p->object);
        h.contacts.push_back({pos, glm::distance(pos, me), p->downed});
    }
    if (const Plane* t = findId(m_targetId)) {
        CombatHud::Target tg;
        tg.position = at(*t->object);
        tg.range = glm::distance(tg.position, me);
        const glm::vec3 los = tg.range > 1e-3f ? (tg.position - me) / tg.range : glm::vec3(0, 0, -1);
        tg.closure = -glm::dot(t->velocity - (mine ? mine->velocity : glm::vec3(0.0f)), los);
        const glm::vec3 itsTail = t->object->rotation * glm::vec3(0, 0, 1);
        tg.aspect = glm::degrees(std::acos(std::clamp(glm::dot(itsTail, -los), -1.0f, 1.0f)));
        if (m_lead.valid) tg.lead = m_lead.direction;
        tg.timeOfFlight = m_lead.timeOfFlight;
        tg.health = t->health;
        tg.label = t->label;
        tg.downed = t->downed;
        tg.hitFlash = t->hitFlash;
        h.target = tg;
    }
    return h;
}

std::vector<Multiplayer::LocalPlane> Combat::localPlanes(const VoxelObject* player, uint32_t playerSerial) const {
    std::vector<Multiplayer::LocalPlane> out;
    if (player) out.push_back({player, playerSerial, false, m_playerGuns.trigger && (m_playerGuns.ammo() > 0 || settings.infiniteAmmo)});
    for (const auto& b : m_bots)
        if (b->object) out.push_back({b->object, b->serial, true, b->guns.trigger});
    return out;
}

// --- Each frame --------------------------------------------------------------------------------

void Combat::update(const World& w, float dt) {
    if (dt <= 0.0f) return;
    // Muzzle flashes: a hot, short-lived glowing cube at each firing gun.
    auto muzzleFlash = [&](const Guns& g, glm::vec3 velocity) {
        if (g.flash() <= 0.0f) return;
        for (const glm::vec3& m : g.muzzles()) {
            VoxelParticle f;
            f.position = m;
            f.velocity = velocity;
            f.color = {1.0f, 0.8f, 0.45f};
            f.emissive = 4.0f;
            f.size = 0.14f + 0.08f * random();
            f.endSize = 0.3f;
            f.life = 0.04f;
            f.gravity = 0.0f;
            w.particles.emit(f);
        }
    };
    if (const Plane* me = findId(m_playerId)) muzzleFlash(m_playerGuns, me->velocity);
    for (const auto& b : m_bots)
        if (const Plane* p = b->object ? find(b->object) : nullptr) muzzleFlash(b->guns, p->velocity);
    for (const auto& p : m_planes)
        if (p->kind == Plane::Kind::Remote) muzzleFlash(p->cosmeticGuns, p->velocity);
    // Fires: flames streaming back from where it burns, and thick black smoke.
    for (auto& up : m_planes) {
        Plane& p = *up;
        if (!p.burning) continue;
        const VoxelObject& o = *p.object;
        const glm::vec3 at = glm::vec3(o.localToWorld() * glm::vec4(p.fireLocal, 1.0f));
        p.flames += 70.0f * dt;
        while (p.flames >= 1.0f) {
            p.flames -= 1.0f;
            const bool flame = random() < 0.6f;
            VoxelParticle f;
            f.position = at - p.velocity * (dt * random()) + glm::vec3(random() - 0.5f, random() - 0.5f, random() - 0.5f) * 0.5f;
            f.velocity = p.velocity * (flame ? 0.7f : 0.2f) + glm::vec3(random() - 0.5f, random(), random() - 0.5f) * 2.0f;
            if (flame) {
                f.color = glm::mix(glm::vec3(1.0f, 0.75f, 0.25f), glm::vec3(1.0f, 0.3f, 0.05f), random());
                f.emissive = 6.0f;
                f.size = 0.3f + 0.2f * random();
                f.endSize = 0.2f;
                f.life = 0.25f + 0.3f * random();
                f.gravity = -0.1f;
                f.drag = 2.0f;
            } else {
                f.color = glm::vec3(0.04f + 0.04f * random());
                f.size = 0.25f + 0.15f * random();
                f.endSize = 3.0f;
                f.life = 3.0f + 2.0f * random();
                f.gravity = -0.02f;
                f.drag = 1.2f;
            }
            w.particles.emit(f);
        }
    }
    if (!settings.smokeTrails) return;
    // Damaged airplanes trail smoke, more the worse they are; downed ones pour it out.
    for (auto& up : m_planes) {
        Plane& p = *up;
        if (p.health > 0.85f && !p.downed) continue;
        const float rate = p.downed ? 45.0f : 10.0f + 40.0f * (1.0f - p.health / 0.85f);
        p.smoke += rate * dt;
        const VoxelObject& o = *p.object;
        const glm::vec3 engine = o.position + o.rotation * glm::vec3(0.0f, 0.2f, -2.5f);
        const float dark = p.downed ? 0.06f : 0.16f; // grey from a damaged engine, near black going down
        while (p.smoke >= 1.0f) {
            p.smoke -= 1.0f;
            VoxelParticle s;
            s.position = engine - p.velocity * (dt * random()) + glm::vec3(random() - 0.5f, random() - 0.5f, random() - 0.5f) * 0.4f;
            s.velocity = p.velocity * 0.15f + glm::vec3(random() - 0.5f, random(), random() - 0.5f);
            s.color = glm::vec3(dark + 0.05f * random());
            s.size = 0.2f + 0.12f * random();
            s.endSize = 3.0f;
            s.life = 2.5f + 2.0f * random();
            s.gravity = -0.02f;
            s.drag = 1.0f;
            w.particles.emit(s);
        }
    }
}

void Combat::emitLights(float alpha, double time, std::vector<LightSprite>& sprites, std::vector<PointLight>& lights) const {
    // Tracers: a bright streak (the eye smears a round crossing the view), burning out after ~2.5 s.
    if (settings.tracers)
        for (const Bullet& b : m_bullets) {
            if (!b.tracer || b.age > 2.5f) continue;
            const glm::vec3 head = glm::mix(b.prevPosition, b.position, alpha);
            const float speed = glm::length(b.velocity);
            if (speed < 1.0f) continue;
            const glm::vec3 back = -b.velocity / speed;
            const float streak = std::min(speed * 0.022f, (b.age - 0.03f) * speed);
            // The tracer composition lights a few dozen meters out (and doesn't glare right at the
            // muzzle, next to the chase camera), and burns out after ~2.5 s.
            const float fade = std::clamp((b.age - 0.03f) / 0.05f, 0.0f, 1.0f) * (b.age > 2.0f ? (2.5f - b.age) / 0.5f : 1.0f);
            if (fade <= 0.0f) continue;
            // (The size is the burning composition's glare, not the 13 mm round.)
            // Not too bright: seen from behind, a whole burst stacks up on the boresight, and its bloom
            // must not hide the target.
            constexpr int kDots = 5;
            for (int k = 0; k < kDots; ++k) {
                LightSprite s;
                s.position = head + back * (streak * float(k) / float(kDots - 1));
                s.color = {1.0f, 0.42f, 0.12f};
                s.intensity = 900.0f * fade * (1.0f - 0.12f * float(k));
                s.size = 0.2f;
                sprites.push_back(s);
            }
        }
    // Muzzle flashes light up what's around the guns (the flash itself is a particle, see update: a
    // light sprite this close to the chase camera would bloom into a ball).
    auto flash = [&](const Guns& g) {
        if (g.flash() <= 0.0f) return;
        for (const glm::vec3& m : g.muzzles()) {
            PointLight l;
            l.position = m;
            l.color = {1.0f, 0.75f, 0.4f};
            l.intensity = 0.6f;
            l.range = 3.0f;
            l.castShadows = false;
            lights.push_back(l);
        }
    };
    if (m_player) flash(m_playerGuns);
    for (const auto& b : m_bots) {
        if (!b->object) continue;
        flash(b->guns);
        if (b->lights.valid) b->lights.emit(*b->object, alpha, time, sprites, lights);
    }
    for (const auto& p : m_planes)
        if (p->kind == Plane::Kind::Remote) flash(p->cosmeticGuns);
}

// --- Panel -------------------------------------------------------------------------------------

void Combat::ui() {
    const int rounds = m_roundsFired;
    ImGui::Text("Kills %d   Hits %d of %d rounds (%.1f%%)   Hits taken %d", m_kills, m_hits, rounds,
                rounds ? 100.0f * float(m_hits) / float(rounds) : 0.0f, m_hitsTaken);
    ImGui::SetNextItemWidth(120.0f);
    ImGui::SliderInt("Bots", &settings.bots, 0, 12);
    ImGui::SameLine();
    if (ImGui::Button("Add bot (K)")) settings.bots = std::min(settings.bots + 1, 12);
    ImGui::SameLine();
    if (ImGui::Button("Remove bots")) {
        settings.bots = 0;
        removeBots();
    }
    ImGui::SetNextItemWidth(120.0f);
    ImGui::SliderFloat("Bot skill", &settings.botSkill, 0.0f, 1.0f, "%.2f");
    ImGui::SameLine();
    ImGui::Checkbox("Bots fight each other", &settings.botsFightEachOther);
    ImGui::SameLine();
    ImGui::Checkbox("Respawn", &settings.botsRespawn);
    ImGui::SameLine();
    ImGui::Checkbox("Target drones", &settings.botsPassive);
    ImGui::Checkbox("Infinite ammo", &settings.infiniteAmmo);
    ImGui::SameLine();
    ImGui::Checkbox("Tracers", &settings.tracers);
    ImGui::SameLine();
    ImGui::Checkbox("Smoke trails", &settings.smokeTrails);
    ImGui::SameLine();
    ImGui::Checkbox("Lead by acceleration", &settings.leadUsesAcceleration);
    ImGui::SliderFloat("Target lock cone", &settings.lockCone, 2.0f, 30.0f, "%.0f deg");
    if (ImGui::TreeNode("Guns and ballistics")) {
        GunSpec& g = settings.gun;
        ImGui::SliderFloat("Muzzle velocity (m/s)", &g.round.muzzleVelocity, 300.0f, 1200.0f, "%.0f");
        ImGui::SliderFloat("Ballistic coefficient (G1)", &g.round.ballisticCoefficient, 0.1f, 1.0f, "%.2f");
        ImGui::SliderFloat("Round mass (g)", &g.round.mass, 0.005f, 0.2f, "%.3f kg");
        ImGui::SliderFloat("Rate of fire (rpm per gun)", &g.roundsPerMinute, 200.0f, 1500.0f, "%.0f");
        float mil = g.dispersion * 1000.0f;
        if (ImGui::SliderFloat("Dispersion (mrad, 1 sigma)", &mil, 0.0f, 6.0f, "%.2f")) g.dispersion = mil / 1000.0f;
        ImGui::SliderFloat("Convergence (m)", &g.convergence, 50.0f, 800.0f, "%.0f");
        ImGui::SliderInt("Ammo per gun", &g.ammoPerGun, 50, 2000);
        ImGui::SliderInt("Tracer every", &g.tracerEvery, 0, 10);
        ImGui::SliderFloat("Hit blast radius (m)", &g.damageRadius, 0.05f, 1.0f, "%.2f");
        ImGui::SliderFloat("Hit blast strength", &g.damageStrength, 0.1f, 3.0f, "%.2f");
        ImGui::SliderFloat("Penetration", &g.penetration, 0.0f, 30.0f, "%.1f");
        ImGui::SliderInt("Holes per round at most", &g.maxHoles, 1, 8);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Damage")) {
        ImGui::TextDisabled("Out of the fight when a part has this much left:");
        ImGui::SliderFloat("Any wing panel", &settings.downedWing, 0.0f, 0.95f, "%.2f");
        ImGui::SliderFloat("Stabilizer or fin", &settings.downedTail, 0.0f, 0.95f, "%.2f");
        ImGui::SliderFloat("Engine", &settings.downedEngine, 0.0f, 0.95f, "%.2f");
        ImGui::SliderFloat("All its voxels", &settings.downedStructure, 0.0f, 0.95f, "%.2f");
        ImGui::SliderFloat("Engine fire chance", &settings.engineFireChance, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Fuel tank fire chance", &settings.fuelFireChance, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Burn time to go down (s)", &settings.burnTime, 2.0f, 60.0f, "%.0f");
        ImGui::TreePop();
    }
    for (const BotStatus& s : botStatus())
        ImGui::Text("%s: %s%s, target %s, %d rounds, health %.0f%%, %.0f m/s at %.0f m", s.name.c_str(), s.mode,
                    s.firing ? " (firing)" : "", s.target.empty() ? "-" : s.target.c_str(), s.ammo, s.health * 100.0f, s.speed,
                    s.position.y);
}

} // namespace game
