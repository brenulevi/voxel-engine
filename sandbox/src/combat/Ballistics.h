#pragma once
#include <glm/glm.hpp>

// Exterior ballistics for aircraft guns (gameplay, not engine).
//
// A bullet is a point mass under gravity and air drag. Drag follows the standard G1 drag function
// (drag coefficient against Mach number, the curve ballistic tables are built on) scaled by the
// round's ballistic coefficient, in an ISA atmosphere: thinner air and a lower speed of sound with
// altitude. Bullets keep the velocity of the airplane that fired them. Each step is a midpoint
// (RK2) step, so the lead computing sight, which flies the very same bullet ahead of time, agrees
// with where the real ones go.
namespace game {

// A gun round. The defaults are a 12.7 mm (.50 cal) ball round.
struct BulletSpec {
    float muzzleVelocity = 890.0f;     // m/s, relative to the gun
    float mass = 0.046f;               // kg
    float caliber = 0.0127f;           // m
    float ballisticCoefficient = 0.62f; // G1, lb/in^2 (as printed in ballistic tables)
    float maxLife = 4.0f;              // s before the round is dropped (spent, far out of range)
    float minSpeed = 120.0f;           // m/s: slower than this it can't hurt anything; dropped
};

namespace ballistics {

constexpr float kGravity = 9.81f;

// International Standard Atmosphere up to 20 km (troposphere, then the constant-temperature layer).
float airDensity(float altitude);   // kg/m^3
float speedOfSound(float altitude); // m/s

// G1 standard drag coefficient at a Mach number.
float dragG1(float mach);

// Drag deceleration of a round flying at `velocity` (air at rest) at `altitude`, m/s^2.
glm::vec3 dragAcceleration(const BulletSpec& b, glm::vec3 velocity, float altitude);

// One integration step (midpoint method): position and velocity after dt.
void step(const BulletSpec& b, glm::vec3& position, glm::vec3& velocity, float dt);

// Lead computing gunsight. Where must the gun point (a world direction) for a round fired now
// from `origin` to meet a target at `targetPos` moving with `targetVel` and `targetAccel`?
struct LeadInput {
    glm::vec3 origin{0.0f};            // where the rounds leave (the airplane)
    glm::vec3 shooterVelocity{0.0f};   // the rounds inherit it
    glm::vec3 targetPos{0.0f};
    glm::vec3 targetVel{0.0f};
    glm::vec3 targetAccel{0.0f};       // e.g. a turning target's; zero assumes straight flight
    float maxTime = 3.0f;              // s of flight looked at
    float dt = 1.0f / 60.0f;           // integration step (use the one the bullets use)
};
struct LeadSolution {
    bool valid = false;           // converged, and the round gets there within maxTime
    glm::vec3 direction{0, 0, -1}; // gun direction to fire along (unit)
    float timeOfFlight = 0.0f;    // s
    glm::vec3 impactPoint{0.0f};  // where target and round meet
    float impactSpeed = 0.0f;     // m/s of the round there (relative to the air)
    float miss = 0.0f;            // m the last iteration was still off by
};
LeadSolution solveLead(const BulletSpec& b, const LeadInput& in);

} // namespace ballistics
} // namespace game
