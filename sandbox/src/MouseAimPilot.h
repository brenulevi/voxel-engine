#pragma once
#include "vehicles/Airplane.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// Mouse aim (gameplay, not engine), in the spirit of War Thunder's "instructor": the player points
// at a world direction and this virtual pilot works stick and rudder to fly the airplane there.
// One simple rule set, the same upright, inverted or anywhere in between:
//   1. Far from the aim: roll the shortest way until the aim lies on the lift line (straight above
//      the cockpit, so the stick pulls the nose onto it; or straight under the floor when the aim
//      is close and pushing is quicker than rolling half way round), then pull or push to it.
//      While still rolling it only holds light stick, so it rolls first and pulls second.
//   2. Near the aim: level the wings to the nearest level attitude (upright, or inverted if it is
//      already upside down), tilt the lift a little towards the aim and use rudder for the last
//      few degrees; a small integral learns the steady stick that holds the nose on it.
//   3. Rudder always keeps the airplane coordinated (no sideslip).
//   4. It never pulls or pushes past maxAlpha on its own, so it does not stall the airplane.
// Keys override the axis they hold. After a roll by hand it keeps the bank the player left (knife
// edge, inverted, anything) until the aim is moved well away from the nose.
class MouseAimPilot {
public:
    struct State {
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f}; // airplane body (-Z nose, +Y up, +X right)
        glm::vec3 angularVelocity{0.0f};             // body space: x pitch up, y yaw left, z roll left
        glm::vec3 velocity{0.0f};                    // world space
    };
    struct Gains {
        float pitchGain = 5.0f;
        float pitchDamping = 0.9f;
        float rollGain = 2.2f;
        float rollDamping = 0.6f;
        float nearStart = 0.06f;       // rad: inside this the wings level (near-aim flying) ...
        float nearEnd = 0.5f;         // ... outside this the aim is rolled onto the lift line
        float bankPerOff = 0.0f;       // far: bank from level at most this many rad per rad off the aim
        float pushMax = 0.6f;          // rad: pushes (negative G) only for aims this close to the nose
        float pushMaxRoll = 0.6f;      // rad: ... and only when that takes less roll than this
        float pushPenalty = 0.6f;      // rad of extra roll it accepts to pull instead of push
        float rollGateStart = 0.05f;   // roll error (rad) under which it pulls fully
        float rollGateEnd = 0.25f;      // roll error over which it only holds light stick
        bool adaptiveWeight = true;   // far: tilt the lift above the aim by 1 / G (level turn), at least weightBias
        float maxWeightBias = 0.3f;    // far: at most this much (the 1 / G above is measured, so it lags)
        float pathHold = 6.0f;         // while rolling: stick per rad of flight path below its target (/ cos bank)
        float rollingPull = 0.05f;     // stick it may hold while still rolling
        float liftTilt = 2.0f;         // near the aim: bank (rad) per rad of sideways error ...
        float liftTiltDamping = 0.0f;  // s: ... less while the nose already swings towards it
        float leanTime = 1.6f;         // s: near, lean so a small sideways error closes in about this time
        float nearLiftBias = 0.0f;     // near (body rule): softening of the roll towards the aim
        float nearLevel = 0.8f;        // near (body rule): drift back to level
        float maxLiftTilt = 0.7f;      // ... up to this much
        float weightBias = 0.2f;       // far: lift aimed this much (of world up) above the aim
        float slipGain = 4.0f;         // rudder per rad of sideslip (coordination)
        float yawGain = 1.5f;          // rudder for the last few degrees onto the aim ...
        float fineStart = 0.03f;       // rad: ... fully inside this ...
        float fineEnd = 0.12f;         // ... and none outside this
        float fineSlipGiveway = 0.0f;  // how much coordination gives way to it there
        float yawDamping = 0.5f;
        float maxAlpha = 0.19f;        // rad: pulls no harder than this angle of attack (stall ~0.26)
        float trimRate = 4.0f;         // 1/s
        float yawTrimRate = 0.75f;     // 1/s
        float trimCone = 0.035f;         // rad: the trims learn only this close to the aim
        float holdRelease = 0.26f;     // rad: bank hold ends once the aim is this far from the path
    } gains;
    // Axes the player holds this step (keys override those outputs).
    struct Manual {
        bool pitch = false, roll = false;
    };

    // Stick and rudder (pitch, roll, yaw) for this fixed step; throttle, flaps and brakes untouched.
    game::AirplaneControls fly(const State& s, glm::vec3 aim, float dt, Manual manual);
    game::AirplaneControls fly(const State& s, glm::vec3 aim, float dt) { return fly(s, aim, dt, Manual{}); }
    void reset() {
        m_pitchTrim = m_yawTrim = 0.0f;
        m_hold = m_pushing = m_inverted = false;
        m_hasPrevVelocity = false;
        m_load = 1.0f;
    }
    bool holdingBank() const { return m_hold; }

    // Debug readout of the last step.
    float lastRollError = 0.0f, lastPullGate = 0.0f, lastPitchError = 0.0f, lastYawError = 0.0f, lastPitchTrim = 0.0f;
    bool lastPushing = false;

private:
    float m_pitchTrim = 0.0f, m_yawTrim = 0.0f;
    bool m_hold = false;       // bank hold after a manual roll
    float m_holdBank = 0.0f;
    glm::vec3 m_prevVelocity{0.0f};
    bool m_hasPrevVelocity = false;
    float m_load = 1.0f;
    bool m_pushing = false;    // far from the aim: aim under the floor (push) instead of overhead
    bool m_inverted = false;   // near the aim: level upside down (the player rolled it there)
};
