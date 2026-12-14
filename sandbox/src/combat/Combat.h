#pragma once
#include "MouseAimPilot.h"
#include "combat/BotPilot.h"
#include "combat/Guns.h"
#include "net/Multiplayer.h"
#include "vehicles/Airplane.h"
#include "vehicles/NavLights.h"
#include "world/Effects.h"
#include "voxel/render/LightSprites.h"
#include "voxel/render/VoxelRenderer.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace game {

struct CombatSettings {
    GunSpec gun;
    bool infiniteAmmo = false;
    bool tracers = true;
    bool smokeTrails = true;
    // Lead computing sight: solved out to this range (m); its time of flight looks ahead this far.
    float leadMaxRange = 1500.0f;
    float effectiveRange = 800.0f;   // the sight's "in range" cue
    bool leadUsesAcceleration = true; // lead a turning target by its acceleration too, not only its velocity
    // Targets are picked by the player (the airplane nearest the aim, within lockCone); with this on,
    // the one nearest the nose is picked whenever there is none (test pilots).
    bool autoTarget = false;
    float lockCone = 12.0f;          // deg around the aim the lock reaches
    float lockRange = 12000.0f;      // m
    // An airplane is out of the fight ("downed") once any vital part is gone: what is left of it (the
    // voxels in each part's box) at or under these.
    float downedStructure = 0.8f;    // all its voxels
    float downedWing = 0.6f;         // any one wing panel
    float downedTail = 0.5f;         // the stabilizer (pitch control) or the fin
    float downedEngine = 0.15f;      // the engine
    float burnTime = 15.0f;          // s a fire takes to bring it down
    // Fire: a round that tears into the engine, or the fuel tanks in the inner wing panels, may set it
    // alight. A fire burns more of the airplane away until it goes out (or brings it down).
    float engineFireChance = 0.15f;
    float fuelFireChance = 0.05f;
    // Bots.
    int bots = 0;                    // how many to keep in the air (BOTS=n at startup)
    float botSkill = 0.6f;           // 0..1
    bool botsFightEachOther = false; // free for all; otherwise bots are one team against the humans
    bool botsPassive = false;        // target drones: they only orbit, never attack or evade
    bool botsRespawn = true;
    float respawnDelay = 8.0f;       // s
    float spawnDistance = 1800.0f;   // m from the player
    float spawnHeight = 500.0f;      // m above the ground, at least
    bool logHits = false;            // every hit in the log: where on the airplane, voxels taken out
};

// What the head-up display shows of the fight.
struct CombatHud {
    struct Target {
        glm::vec3 position{0.0f}; // interpolated, for the frame
        float range = 0.0f;       // m
        float closure = 0.0f;     // m/s, positive when closing
        float aspect = -1.0f;     // deg between its tail and us: 0 behind it, 180 head on (-1: unknown)
        std::optional<glm::vec3> lead; // gun direction that hits it (world), when solved
        float timeOfFlight = 0.0f;
        float health = 1.0f;      // structure left, 0..1
        std::string label;
        bool downed = false;
        float hitFlash = 0.0f;    // 1 right after our hit, fades
    };
    std::optional<Target> target;
    struct Contact {
        glm::vec3 position{0.0f};
        float range = 0.0f;
        bool downed = false;
    };
    std::vector<Contact> contacts; // the other airplanes
    int ammo = 0, ammoMax = 0;
    bool firing = false;
    bool armed = false;            // the player has guns
    float effectiveRange = 800.0f;
    std::string message;           // "SPLASH", "SHOT DOWN"
    float messageAge = 1e9f;       // s since it came
    int kills = 0;
};

// The fight: everyone's guns and rounds in flight, hits and damage, bots, targets, the gunsight's
// solution. Every airplane is a VoxelObject in the scene; hits carve its voxels, so the flight
// model (Airplane) loses lift and power where it was hit, and a wing shot through stops lifting.
//
// Call order each fixed step: beforePhysics (bots fly), the scene's step, afterPhysics (guns fire,
// rounds fly and hit). Once a frame: update (smoke trails) and emitLights (tracers, muzzle flashes,
// the bots' lights).
class Combat {
public:
    CombatSettings settings;

    struct World {
        voxel::Scene& scene;
        voxel::ParticleSystem& particles;
        Effects& effects;
        const voxel::TerrainMap* map = nullptr; // null: flat ground at y = 0
        Multiplayer* multiplayer = nullptr;
    };
    // A bot crashed: the game's blast (effects, the crater for everyone).
    std::function<void(glm::vec3 at, float radius, float strength)> onBotCrash;

    Combat();
    ~Combat();

    // player: the local player's airplane (null when there is none).
    void beforePhysics(const World& w, voxel::VoxelObject* player, Airplane* playerAirplane, float dt);
    void afterPhysics(const World& w, float dt);
    void update(const World& w, float dt); // per frame
    void sceneCleared();                   // everything in the scene is gone (bots too)
    void playerCrashed();                  // the player's airplane hit the ground hard

    bool playerTrigger = false;            // the player holds the trigger
    // Locks the airplane nearest viewDir (seen from eye) within settings.lockCone; the next one when
    // that is the current target already. False, and the target unchanged, when none is there.
    bool targetAt(glm::vec3 eye, glm::vec3 viewDir);
    CombatHud hud(float alpha) const;

    void emitLights(float alpha, double time, std::vector<voxel::LightSprite>& sprites,
                    std::vector<voxel::PointLight>& lights) const;
    // The airplanes flown here, for the multiplayer.
    std::vector<Multiplayer::LocalPlane> localPlanes(const voxel::VoxelObject* player, uint32_t playerSerial) const;
    // A hit someone else made (multiplayer): localPoint in the target's grid units.
    // quiet: an old hit made again (a late join, a rebuilt copy): no sparks, no fire.
    void applyHit(voxel::VoxelObject& target, glm::vec3 localPoint, float radius, float strength, bool quiet = false);

    bool spawnBot(); // near the player; false if there is nowhere to put it yet
    void removeBots();
    int botCount() const { return int(m_bots.size()); }
    // Statistics (headless tests).
    int kills() const { return m_kills; }
    int playerHits() const { return m_hits; }
    int roundsFired() const { return m_roundsFired; }
    int hitsTaken() const { return m_hitsTaken; }
    int botHits() const { return m_planeHitsByBots; }
    int downedBots() const;
    struct BotStatus {
        std::string name, target;
        const char* mode = "";
        bool firing = false, downed = false;
        glm::vec3 position{0.0f};
        float speed = 0.0f, health = 1.0f;
        int ammo = 0;
        AirplaneTelemetry telemetry;
        AirplaneControls inputs; // stick and rudder of the last step
        glm::vec3 aim{0.0f};
    };
    std::vector<BotStatus> botStatus() const;

    void ui(); // ImGui widgets (inside an open window)

private:
    struct Bot;
    struct Plane;
    Plane* find(const voxel::VoxelObject* o);
    const Plane* findId(int id) const;
    Plane* findId(int id);
    bool hostile(const Plane& a, const Plane& b) const;
    void refreshPlanes(const World& w, float dt);
    void flyBot(const World& w, Bot& bot, float dt);
    void fireGuns(const World& w, float dt);
    void flyBullets(const World& w, float dt);
    void judgeDowned(const World& w);
    void botLifecycle(const World& w, float dt);
    void solvePlayerLead(const World& w);
    void autoTarget();
    // A hit's blast at localPoint (its grid). shooterId: Combat's id of who fired (-1: none or unknown).
    void damage(Plane& p, glm::vec3 localPoint, float radius, float strength, glm::vec3 dir, float impulse, int shooterId,
                bool canIgnite);
    void burn(const World& w, float dt);
    double roundClock(const World& w) const;        // the clock rounds are timed with (shared when online)
    void stampRounds(const World& w, size_t first); // rounds from m_bullets[first]: where they came from
    const AirplaneSpec& specOf(const Plane& p);
    void hitEffects(const voxel::VoxelObject& o, glm::vec3 world, const std::vector<voxel::VoxelObject::RemovedVoxel>& gone,
                    glm::vec3 velocity);
    void impactEffects(const World& w, glm::vec3 at, glm::vec3 dir, bool water);
    float groundAt(const World& w, float x, float z) const; // ground or water surface
    float random();
    void message(const std::string& text);
    const AirplaneSpec& trainerSpec(); // remote airplanes' guns

    std::vector<std::unique_ptr<Plane>> m_planes;
    std::vector<std::unique_ptr<Bot>> m_bots;
    std::vector<Bullet> m_bullets;
    voxel::VoxelObject* m_player = nullptr;
    Airplane* m_playerAirplane = nullptr;
    int m_playerId = -1;
    Guns m_playerGuns;
    const voxel::VoxelObject* m_playerGunsFor = nullptr; // the airplane the guns were loaded for
    int m_targetId = -1;
    ballistics::LeadSolution m_lead;
    float m_time = 0.0f;
    float m_respawnAt = 0.0f;
    int m_nextId = 1, m_nextBot = 1;
    uint32_t m_nextSerial = 1;
    uint32_t m_rng = 0xC0FFEE11u;
    std::string m_message;
    float m_messageTime = -1e9f;
    std::unique_ptr<AirplaneSpec> m_trainerSpec;
    struct FullCounts {
        size_t solid = 0;
        std::vector<int> parts;
        int engine = 0;
    } m_trainerFull; // an intact trainer's voxels (with m_trainerSpec)
    // From the last step's World (for spawning bots and for hits that come from the network).
    voxel::Scene* m_scene = nullptr;
    const voxel::TerrainMap* m_map = nullptr;
    voxel::ParticleSystem* m_particles = nullptr;
    Multiplayer* m_multiplayer = nullptr;
    bool m_fireAuthority = true; // we decide about fires (offline, or hosting)
    uint32_t m_roundCount = 0;
    // Statistics.
    int m_kills = 0, m_hits = 0, m_hitsTaken = 0, m_roundsFired = 0;
    int m_planeHitsByBots = 0;
};

} // namespace game
