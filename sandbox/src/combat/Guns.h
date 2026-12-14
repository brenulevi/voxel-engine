#pragma once
#include "combat/Ballistics.h"
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace voxel { class VoxelObject; }

namespace game {

// An airplane's fixed forward guns, all of one kind. The mounts (muzzles, in body space) come with
// the airplane (AirplaneSpec::gunMounts); they are harmonized so their rounds cross the boresight
// (the body's -Z axis through the airplane's center) at the convergence range.
struct GunSpec {
    BulletSpec round;               // defaults: 12.7 mm ball
    float roundsPerMinute = 800.0f; // per gun
    int ammoPerGun = 400;
    float convergence = 300.0f;     // m
    float dispersion = 0.0015f;     // rad, standard deviation of each round's direction (about 3 mil cone)
    int tracerEvery = 5;            // every n-th round is a tracer (0: none)
    // What a hit does: a small blast in the target (VoxelObject::carveSphere) at the hit point.
    // Generic skin (hardness 0.4) breaks ~2 voxels around it, metal (0.85) about the voxel hit.
    float damageRadius = 0.25f;     // m
    float damageStrength = 1.5f;
    // A round goes on through what it hits (skin is thin), making a hole each time it meets the
    // airplane's voxels again, until this is used up: each hole costs 1 + 6 * the material's
    // hardness (glass ~1, skin ~3.4, metal ~6), scaled down as the round slows.
    float penetration = 9.0f;
    int maxHoles = 4;
};

// One round in flight.
struct Bullet {
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    glm::vec3 prevPosition{0.0f}; // at the previous step (tracer streaks, interpolation)
    float age = 0.0f;             // s
    float stepTime = 0.0f;        // s to fly in the coming step (less than dt for a round just fired)
    const voxel::VoxelObject* shooter = nullptr; // never hits its own airplane
    int shooterId = -1;           // Combat's id of who fired it (hit credit)
    bool tracer = false;
    bool cosmetic = false;        // fired by a remote player: only for the look, their game decides hits
    // Where it came from (multiplayer: the host checks a hit against this).
    uint32_t round = 0;           // the shooter's count
    double fireTime = 0.0;        // shared clock when it left the muzzle
    glm::vec3 firePos{0.0f}, fireVel{0.0f};
};

// The trigger, the ammunition and the cycling of one airplane's guns.
class Guns {
public:
    bool trigger = false;
    bool infiniteAmmo = false;

    // Full ammunition for this many guns.
    void reload(const GunSpec& spec, size_t gunCount);
    // Fires what the guns fire during the last dt (call after the physics step, with the airplane's
    // transform and motion at its end). Rounds fired part way through the step get a shorter first
    // step, so a burst is evenly spaced.
    void update(const GunSpec& spec, const std::vector<glm::vec3>& mounts, glm::vec3 position, glm::quat rotation,
                glm::vec3 velocity, glm::vec3 angularVelocity, float dt, std::vector<Bullet>& out,
                const voxel::VoxelObject* shooter, int shooterId, bool cosmetic = false);

    int ammo() const;     // rounds left in all guns
    int ammoMax() const { return m_ammoMax; }
    int fired() const { return m_fired; }
    float flash() const { return m_flash; } // > 0 right after a round left: muzzle flash
    // Muzzle world positions of the last update.
    const std::vector<glm::vec3>& muzzles() const { return m_muzzles; }
    // Direction a gun fires along, in body space (harmonized to the convergence range).
    static glm::vec3 boreDirection(const GunSpec& spec, glm::vec3 mount);

private:
    float random(); // 0..1
    float gaussian();
    std::vector<float> m_cooldown; // s until each gun can fire its next round
    std::vector<int> m_ammo;
    std::vector<int> m_rounds; // fired by each gun since the reload (every n-th is a tracer)
    std::vector<glm::vec3> m_muzzles;
    int m_ammoMax = 0;
    int m_fired = 0;
    float m_flash = 0.0f;
    uint32_t m_rng = 0x1234567u;
};

} // namespace game
