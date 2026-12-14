#pragma once
#include "combat/Ballistics.h"
#include "net/FlightCheck.h"
#include "vehicles/NavLights.h"
#include "world/DayCycle.h"
#include "voxel/net/NetSession.h"
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace voxel { class Scene; class VoxelObject; }

namespace game {

// The game's multiplayer, on the engine's NetSession: everyone flies their own airplane and sees the
// others', and blasts (clicks, crashes) carve the same craters everywhere.
//
// - Each player's airplane is an entity they own (kind kAirplane). Remote airplanes are built from
//   the same model and added as kinematic bodies: moved to where the network says each physics step,
//   they push debris and can be hit, but nothing pushes them.
// - Blasts go through the host so every peer applies them in the same order: a client asks
//   (kBlastRequest), the host applies it and tells everyone (kBlast). A blast the sender already
//   made itself (an airplane crash) isn't made twice there. The host keeps the list and sends it
//   to whoever joins later. Terrain::addCrater makes sure tiles that aren't loaded get them too.
//
// - Every airplane a game flies is replicated: the player's and its bots (spawn data: a bot flag).
//   Each state carries whether its guns are firing (the others draw its tracers).
// - Gun hits: the shooter sees the target where its rounds hit it, so it says where on the airplane,
//   in the airplane's own grid: the hole is then the same on the owner's airplane and on everyone's
//   copy of it, however far they see it from its real place. A client asks the host (kHitRequest)
//   with the round's story: when and where it was fired, its velocity, when it hit and when it saw
//   the target there. The host checks it against its own record of where every airplane was (a few
//   seconds of history, so the check knows lag):
//     - the shooter is an airplane of the one asking, its guns were firing then, and the round left
//       from its gun muzzles along its guns at the guns' muzzle velocity;
//     - flown again with the same ballistics, the round passes through the target where it says,
//       with the target where it was at that time;
//     - no more rounds a second than its guns fire, no more holes per round than a round makes;
//   then applies it and tells everyone (kHit). The shooter doesn't make the hole in someone else's
//   airplane until the host has said so (it shows the sparks at once), so a refused hit leaves
//   nothing behind.
// - Fire is the host's: it decides whether a hit sets an airplane alight, burns it (the burning
//   comes to everyone as hits, also to its owner) and says who burns where (kFire). No owner can
//   make its airplane fireproof, nor set others alight.
// - Every peer keeps the hits each airplane took; the host sends them (and the fires) to whoever
//   joins later, and a copy of an airplane built again (blasted apart, the scene rebuilt) gets them
//   again, so everyone sees the same damage.
//
// - The time of day is the host's: its day clock (world/DayCycle.h), timed on the shared clock, goes
//   to everyone when it changes and to whoever joins (kDayClock). Every player then works out the
//   same hour from the shared clock each frame. Only the host (or a game offline) can change it.
//
// Start with NET_HOST=port or NET_JOIN=host:port, NET_PASSWORD=... to keep strangers out (NET_LOSS=0..1, NET_LATENCY=ms, NET_JITTER=ms to
// try bad networks), or from the Multiplayer panel.
class Multiplayer {
public:
    enum Kind : uint16_t { kAirplane = 1 };
    enum Message : uint8_t { kBlastRequest = 1, kBlast = 2, kHit = 3, kHitRequest = 4, kFire = 5, kDayClock = 6 };

    // How the game makes a blast: carve the scene, effects, remember it in the terrain.
    std::function<void(glm::vec3 at, float radius, float strength)> applyBlast;
    // How the game applies a gun hit someone else made: localPoint in the target's grid units.
    // quiet: just the hole (an old hit made again, or our own hit the host confirmed: we showed
    // its sparks already).
    std::function<void(voxel::VoxelObject& target, glm::vec3 localPoint, float radius, float strength, bool quiet)> applyHit;

    // An airplane flown here (the player's, a bot), to replicate. serial: changes when it is
    // respawned (a new entity, even if the object happens to reuse the old one's memory).
    struct LocalPlane {
        const voxel::VoxelObject* object = nullptr;
        uint32_t serial = 0;
        bool bot = false;
        bool trigger = false;
    };
    // Someone else's airplane, as it is in the scene here.
    struct RemotePlane {
        voxel::net::PeerId owner = 0;
        voxel::VoxelObject* object = nullptr;
        bool bot = false;
        bool trigger = false;
    };
    // The story of the round behind a hit (what the host checks).
    struct Round {
        uint32_t id = 0;            // the shooter's count of its rounds
        double fireTime = 0.0;      // shared clock (session().time()) when it left the muzzle
        glm::vec3 firePos{0.0f};    // where it left, world
        glm::vec3 fireVel{0.0f};    // its velocity then (the airplane's plus the muzzle velocity)
        double hitTime = 0.0;       // shared clock at the end of the physics step it hit in
        double targetTime = 0.0;    // when the target was where we saw it then (hit() fills it in)
    };
    // Host checks on gun hits (the game sets the gun numbers from its own guns).
    struct HitRules {
        BulletSpec round;               // the guns' ammunition (ballistics, muzzle velocity)
        float roundsPerSecond = 32.0f;  // all guns of one airplane, with some slack
        int maxHoles = 4;               // a round makes at most this many
        float maxRadius = 0.4f;         // m, of one hole
        float maxStrength = 2.0f;
        float muzzleSlack = 6.0f;       // m: the round left this near the shooter's center (muzzles ~2 m out)
        float boreSlack = 0.05f;        // rad: its direction this near the nose (bore, dispersion, interpolation)
        float speedSlack = 0.06f;       // its speed off the gun's muzzle velocity, at most this fraction
        float pathSlack = 3.0f;         // m: the hole this near the round's path (plus the target's motion in a step)
        float history = 4.0f;           // s of poses kept (older rounds can't be checked: refused)
    } hitRules;

    Multiplayer();
    ~Multiplayer();

    void readEnv();
    bool host(uint16_t port);
    bool join(const std::string& address);
    void leave(voxel::Scene& scene);
    // After Scene::clear(): the remote airplanes are gone (rebuilt at their next state), and ours
    // gets a new entity when there is one again.
    void sceneCleared();
    bool online() const { return m_net.online(); }
    bool isHost() const { return m_net.isHost(); }
    voxel::net::NetSession& session() { return m_net; }
    const voxel::net::NetSession& session() const { return m_net; }
    // The shared clock at the end of the physics step being run (what rounds are timed with).
    double simTime() const { return m_netTime + m_stepTime; }

    // Every frame: the local airplanes' states out (an empty list: none right now), network in.
    void update(voxel::Scene& scene, std::span<const LocalPlane> localPlanes, double now);
    // Every physics step, before Scene::fixedUpdate: remote airplanes move to where they were.
    void fixedUpdate(voxel::Scene& scene, float dt);

    // A blast made here: everyone gets it. alreadyApplied: the caller made it itself (a crash);
    // otherwise it is made through applyBlast (at once when offline or hosting, else when the host
    // confirms it).
    void blast(glm::vec3 at, float radius, float strength, bool alreadyApplied);

    // Every blast of this session so far (on every peer), oldest first: to carve again into a
    // terrain that was made after them.
    struct Blast {
        glm::vec3 at;
        float radius, strength;
        voxel::net::PeerId by;
        bool appliedByOwner;
    };
    const std::vector<Blast>& blasts() const { return m_blasts; }

    // Remote airplanes' lights.
    void emitLights(float alpha, double time, std::vector<voxel::LightSprite>& sprites,
                    std::vector<voxel::PointLight>& lights) const;
    // Remote airplanes (in the scene): to show, target and shoot at.
    std::vector<RemotePlane> remotePlanes() const;

    // A gun hit made here by one of our airplanes (shooter) on an airplane (ours or someone else's).
    // localPoint: in the target's grid units. Host: it was applied here already; everyone gets it.
    // Client: the host checks it (round) first; a target of ours we hit already, someone else's
    // gets its hole when the host confirms it (see deferHole). False if offline, or the target or
    // the shooter isn't a replicated airplane.
    bool hit(const voxel::VoxelObject* target, const voxel::VoxelObject* shooter, glm::vec3 localPoint, float radius,
             float strength, const Round& round);
    // Should a hit on this airplane wait for the host before its hole is made? (A client hitting
    // someone else's airplane.)
    bool deferHole(const voxel::VoxelObject* target) const;
    int hitsRejected() const { return m_hitsRejected; } // host: requests that failed its checks

    // Host: every remote airplane's reported flight is checked against what the airplane can do
    // (FlightCheck). One whose flight isn't believable may not hit anything until it is again.
    FlightLimits flightLimits;                        // (the game sets them from its airplane)
    std::function<float(float x, float z)> groundHeight; // optional, for the flight check
    bool flightTrusted(const voxel::VoxelObject* remoteAirplane) const;
    struct FlightReport {
        voxel::net::PeerId owner;
        bool bot, trusted;
        float suspicion;
        int violations;
        std::string last;
    };
    std::vector<FlightReport> flightReports() const;
    const std::string& lastRejection() const { return m_lastRejection; }

    // Fire. The one who decides about fires (the host, or offline: the game itself).
    bool fireAuthority() const { return !m_net.online() || m_net.isHost(); }
    // Host: an airplane (any) caught fire at localPoint, or its fire went out.
    void setFire(const voxel::VoxelObject* airplane, bool burning, glm::vec3 localPoint);
    // Host: the fire burned a hole in it (applied here already): everyone gets it.
    void fireHit(const voxel::VoxelObject* airplane, glm::vec3 localPoint, float radius, float strength);
    // Client: does this airplane (any) burn, and where (as the host said)?
    bool fireOf(const voxel::VoxelObject* airplane, glm::vec3& localPoint) const;

    // Time of day. The clock is timed on clockNow(): the shared clock online, the local one offline
    // (it carries on across going online and offline without a jump, unless the host's differs).
    bool dayClockAuthority() const { return !m_net.online() || m_net.isHost(); }
    double clockNow() const { return m_net.online() ? m_net.time() : m_localNow; }
    double hour() const { return m_dayClock.hourAt(clockNow()); }
    const DayClock& dayClock() const { return m_dayClock; }
    // Host or offline: the new hour and speed, for everyone. A client can't (false).
    bool setHour(double hour);
    bool setDaySpeed(float hoursPerSecond);

    void ui(voxel::Scene& scene); // ImGui panel

private:
    void updateNet(voxel::Scene& scene, std::span<const LocalPlane> localPlanes);
    void sendDayClock(voxel::net::PeerId to);
    DayClock m_dayClock;
    double m_localNow = 0.0;     // the `now` of the last update
    double m_lastClock = 0.0;    // clockNow() at the last update, to see the clock jump
    double m_lastLocalNow = -1.0;
    bool m_hostDayClock = false; // a client that has the host's day clock
    struct Hit {
        glm::vec3 point;
        float radius, strength;
    };
    // Where an airplane was: a few seconds of its poses.
    struct Pose {
        double t;
        glm::vec3 position;
        glm::quat rotation;
        glm::vec3 velocity;
        bool trigger;
    };
    using PoseHistory = std::deque<Pose>;
    struct Remote {
        voxel::net::PeerId owner = 0;
        voxel::VoxelObject* object = nullptr; // owned by the scene, null until its first state
        NavLights lights;
        bool bot = false;
        bool trigger = false;
        std::vector<Hit> hits; // every hit it took (made again on a new copy)
        PoseHistory poses;
        FlightCheck flight;    // host: is what its owner reports a flight it could fly?
    };
    struct Fire {
        bool burning = false;
        glm::vec3 point{0.0f};
    };
    void onMessage(voxel::net::PeerId from, uint8_t type, voxel::net::ByteReader& r);
    void hostBlast(const Blast& b); // host: apply and tell everyone
    void sendBlast(voxel::net::PeerId to, const Blast& b);
    void dropRemote(voxel::Scene& scene, voxel::net::EntityId id);
    void despawnLocal();
    // Hits: an entity's id, its object here, the record of what it took, where it was at a time.
    voxel::net::EntityId entityOf(const voxel::VoxelObject* object) const;
    voxel::VoxelObject* entityObject(voxel::net::EntityId id) const;
    std::vector<Hit>* hitRecord(voxel::net::EntityId id);
    bool poseAt(voxel::net::EntityId id, double t, Pose& out) const;
    static void record(PoseHistory& h, const Pose& p, double keep);
    // Host: is this request sound? (Else false and why, in m_lastRejection.)
    bool checkHit(voxel::net::PeerId from, voxel::net::EntityId shooter, voxel::net::EntityId target, const Hit& h, const Round& round);
    // Host: record a hit, apply it here (unless the one who made it is us) and tell everyone.
    void hostHit(voxel::net::PeerId by, voxel::net::EntityId target, const Hit& h);
    void sendHit(voxel::net::PeerId to, voxel::net::PeerId by, voxel::net::EntityId target, const Hit& h);
    void sendFire(voxel::net::PeerId to, voxel::net::EntityId id, const Fire& f);

    voxel::net::NetSession m_net;
    struct LocalEntity {
        voxel::net::EntityId id = 0;
        uint32_t serial = 0;
        std::vector<Hit> hits; // (the host sends them to late joiners)
        PoseHistory poses;
        bool trigger = false;
    };
    // Host: rounds each shooter entity may still use, and the holes each recent round made.
    struct RoundBudget {
        float tokens = 0.0f;
        double time = -1.0;
        std::unordered_map<uint32_t, std::pair<int, double>> holes; // round id -> holes, time
    };
    std::unordered_map<voxel::net::EntityId, RoundBudget> m_roundBudget;
    int m_hitsRejected = 0;
    std::string m_lastRejection;
    std::unordered_map<voxel::net::EntityId, Fire> m_fires; // (host: what it decided; clients: what it said)
    std::unordered_map<const voxel::VoxelObject*, LocalEntity> m_local; // our replicated airplanes
    std::unordered_map<voxel::net::EntityId, Remote> m_remotes;
    std::vector<voxel::net::EntityId> m_despawned; // to take out of the scene on the next update
    std::vector<Blast> m_blasts;                   // the host sends them to late joiners
    double m_netTime = 0.0;                        // time() at the last update
    float m_stepTime = 0.0f;                       // physics time run since then
    voxel::Scene* m_scene = nullptr;               // for callbacks that need it
    char m_joinAddress[64] = "127.0.0.1:27015";
    int m_hostPort = 27015;
    // Host: blasts each player may still ask for (a few a second, so nobody can flood the others).
    struct BlastBudget {
        float tokens = 8.0f;
        double time = 0.0;
    };
    static constexpr float kBlastsPerSecond = 4.0f, kBlastBurst = 8.0f;
    std::unordered_map<voxel::net::PeerId, BlastBudget> m_blastBudget;
};

} // namespace game
