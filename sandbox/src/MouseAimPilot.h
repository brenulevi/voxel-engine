#pragma once
#include "vehicles/Airplane.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// Mouse aim (gameplay, not engine): the player points at a world direction and this virtual pilot
// works stick and rudder to fly the airplane there the way a real pilot would:
//   1. roll first, until the aim is "above" the cockpit (in the airplane's plane of symmetry),
//   2. then pull, only once the bank is about right (just enough back pressure while rolling),
//   3. rudder keeps the turn coordinated (no sideslip) instead of skidding the nose around,
//   4. near the aim, level the wings and hold the nose on it with a small trim integral.
// It never pulls past maxAlpha on its own, so it does not stall the airplane.
// Bank hold: once the player rolls with the keys, it keeps the bank they left (inverted too) and
// steers the nose to aim in the airplane's own frame (stick in the plane of symmetry, rudder
// sideways), until the aim is moved well away from the nose; then it flies the aim as above.
class MouseAimPilot {
public:
    struct State {
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f}; // airplane body (-Z nose, +Y up, +X right)
        glm::vec3 angularVelocity{0.0f};             // body space: x pitch up, y yaw left, z roll left
        glm::vec3 velocity{0.0f};                    // world space
    };
    struct Gains {
        float pitchGain = 3.0f, pitchDamping = 0.9f;
        float rollGain = 2.2f, rollDamping = 0.6f;
        float maxBank = 1.2f;          // rad (70 deg) for turns
        float bankPerHeading = 2.5f;   // bank (rad) per rad of heading error, up to maxBank
        float rollGateStart = 0.12f;   // bank error (rad) under which it pulls fully
        float rollGateEnd = 0.5f;      // bank error over which it only holds light back pressure
        float rollingPull = 0.12f;     // stick it may hold while still rolling
        float elevGain = 5.0f;         // turning: stick per rad of nose height error vs the aim
        float elevDamping = 1.0f;      // turning: stick per rad/s of nose height change
        float turnHoldI = 3.0f;        // turning: how fast it learns the back pressure a turn needs
        float slipGain = 4.0f;        // rudder per rad of sideslip (coordination)
        float yawGain = 1.5f;          // rudder for the last few degrees onto the aim
        float yawDamping = 0.5f;
        float maxAlpha = 0.19f;        // rad: pulls no harder than this angle of attack (stall ~0.26)
        float trimRate = 0.5f;         // 1/s
        float holdRelease = 0.26f;     // rad: bank hold ends once the aim is this far from the nose
    } gains;
    // Axes the player holds this step (keys override those outputs).
    struct Manual {
        bool pitch = false, roll = false;
    };

    // Stick and rudder (pitch, roll, yaw) for this fixed step; throttle, flaps and brakes untouched.
    game::AirplaneControls fly(const State& s, glm::vec3 aim, float dt, Manual manual);
    game::AirplaneControls fly(const State& s, glm::vec3 aim, float dt) { return fly(s, aim, dt, Manual{}); }
    void reset() {
        m_pitchTrim = m_yawTrim = m_turnPull = 0.0f;
        m_hasPrev = false;
        m_hold = false;
    }
    bool holdingBank() const { return m_hold; }

    // Debug readout of the last step.
    float lastBankError = 0.0f, lastPullGate = 0.0f, lastPitchError = 0.0f, lastYawError = 0.0f, lastPitchTrim = 0.0f;

private:
    float m_pitchTrim = 0.0f, m_yawTrim = 0.0f;
    float m_turnPull = 0.0f;   // learned back pressure for the current turn
    float m_prevElev = 0.0f;   // nose height last step (for its rate)
    bool m_hasPrev = false;
    bool m_hold = false;       // bank hold after a manual roll
    float m_holdBank = 0.0f;
};
