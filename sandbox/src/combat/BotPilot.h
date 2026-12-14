#pragma once
#include "combat/Guns.h"
#include <cstdint>
#include <functional>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace game {

// A dogfighting AI. It decides where to point the airplane (a world direction, like a mouse-aim
// player), how much throttle and when to fire; MouseAimPilot then flies it there, so bots fly by the
// same rules and limits as the player.
//
// In order of priority:
//   Recover  the ground is coming (looked ahead along the flight path) or it is too low: climb.
//   Energy   too slow to fight: unload and dive a little to pick up speed.
//   Extend   about to collide with the target: break away, then come back.
//   Defend   a hostile sits behind it within gun range and points at it: break turn towards the
//            attacker's side with vertical jinks, so its lead keeps changing.
//   Attack   lead pursuit: point where the guns' rounds meet the target (the same lead computing
//            solution as the player's sight), close in at a speed that doesn't overshoot, and fire
//            bursts when the nose is on the solution and the target is in range.
//   Patrol   no target: orbit at its patrol height.
// Skill (0..1) sets the aim noise, how long it takes to notice an attacker, how tight a solution it
// waits for before firing and its range discipline.
struct BotSelf {
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    float heightAboveGround = 1000.0f;
};

struct BotContact {
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    glm::vec3 acceleration{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct BotOrders {
    enum class Mode { Patrol, Attack, Defend, Extend, Energy, Recover };
    Mode mode = Mode::Patrol;
    glm::vec3 aim{0.0f, 0.0f, -1.0f}; // world direction to fly the nose to
    float throttle = 1.0f;
    bool trigger = false;
};

// Where to put the mouse aim to bring the nose onto `target` briskly: past it, by `gain` times the
// angle between them (at most maxAngle from the nose), the way a player leads the mouse. Not needed
// with MouseAimPilot any more (it follows a moving aim without lag; leading the mouse on top of that
// overshoots), so gain 1 (the target itself) is the default.
glm::vec3 overAim(glm::vec3 nose, glm::vec3 target, float gain = 1.0f, float maxAngle = 0.6f);

class BotBrain {
public:
    struct Settings {
        float skill = 0.6f;
        float gunRange = 700.0f;     // fires inside this (scaled down for poor skill)
        float patrolHeight = 600.0f; // m above the ground
        float floorHeight = 150.0f;  // m above the ground it doesn't go below on its own
        bool useAcceleration = true; // leads a turning target by its acceleration too
    } settings;

    using GroundFn = std::function<float(float x, float z)>;
    BotOrders think(const BotSelf& self, const BotContact* target, const BotContact* threat, const GunSpec& gun,
                    const GroundFn& ground, float dt);
    static const char* modeName(BotOrders::Mode m);
    void seed(uint32_t s) { m_rng = s ? s : 1u; }

private:
    float random(); // 0..1
    uint32_t m_rng = 0x9E3779B9u;
    float m_time = 0.0f;
    float m_extendUntil = -1.0f, m_defendUntil = -1.0f, m_recoverUntil = -1.0f;
    float m_threatSeen = 0.0f;     // s the current threat has been there (reaction time)
    float m_jinkAt = 0.0f, m_jink = 0.3f;
    float m_burstUntil = -1.0f, m_pauseUntil = -1.0f;
    glm::vec2 m_noise{0.0f}, m_noiseTarget{0.0f};
    float m_noiseAt = 0.0f;
    float m_patrolSign = 1.0f;
};

} // namespace game
