#pragma once
#include "vehicles/Airplane.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// Mouse aim (gameplay, not engine), in the spirit of War Thunder's "instructor": the player points
// at a world direction and this virtual pilot works stick and rudder to fly the nose there.
//
// One continuous law, no modes that hand over to each other (every hand-over is a place for the
// stick to pump):
//   1. The nose should swing towards the aim at a rate proportional to the angle between them, plus
//      the rate the aim itself moves at (so a steadily dragged aim is followed without lag), less a
//      little of the rate the nose already closes on it at (so it does not overshoot). Sideways,
//      near the aim, gentler: that goes through the bank, a slower loop (the rudder does the rest).
//   2. Turning the flight path at that rate takes an acceleration across it; the wing must make that
//      plus what holds the airplane up against gravity. That is the wanted lift, a vector across the
//      nose. It is capped at the G the pilot allows (and the airplane can make at this speed), the
//      turn giving way first, so a hard turn banks to where the lift still holds the height.
//   3. Ailerons roll the lift line (straight above the cockpit) onto the wanted lift. Near the aim the
//      wanted lift is mostly the weight, so the wings stay about level and lean a little towards it.
//   4. Elevator: the load along the lift line is the share of the wanted lift that lies along it (no
//      more than keeps the height while it is still banked over), so it pulls as the bank comes
//      round, not before and not after. The load is held by a pitch rate loop (v q / g plus the
//      weight's share along the lift line is the load), which never pulls past the G limit or maxAlpha.
//   5. For an aim a little under the nose it pushes (negative G) rather than rolling upside down.
//   6. Rudder keeps the airplane coordinated and points the nose for the last few degrees (there
//      coordination gives way to it: small corrections are a quick flat yaw, as in War Thunder).
// Its aim may move freely: it measures how fast and leads it, so the game feeds it the camera
// direction (or a gun solution) as it is, with no over-aiming on top.
//
// Keys (assisted, like a hand on the stick with the instructor still watching): they ease in and
// out instead of slamming the stick. The pitch key asks for a load between the one that holds the
// flight path and the most allowed (so it never stalls or over-Gs), the roll key for a roll rate,
// the rudder key adds rudder over the coordination. With mouse aim they fly the axis they hold and
// the aim takes it back when they are let go; after a roll by hand it keeps the bank the player
// left (knife edge, inverted, anything) until the aim is moved well away from the nose. Keyboard
// flying (flyKeys) uses them for every axis: let go, it holds the bank and the climb or dive.
class MouseAimPilot {
public:
    struct State {
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f}; // airplane body (-Z nose, +Y up, +X right)
        glm::vec3 angularVelocity{0.0f};             // body space: x pitch up, y yaw left, z roll left
        glm::vec3 velocity{0.0f};                    // world space
    };
    struct Gains {
        // Where the nose goes.
        float turnGain = 2.2f;         // 1/s: nose swing rate per rad off the aim
        float rateDamping = 0.35f;     // s: less this times the rate the nose already swings at (pitch) ...
        float sideDamping = 0.0f;      // s: ... and sideways
        float aimLead = 1.0f;          // share of the aim's own motion added to the swing (0 = none)
        float sideGainNear = 0.3f;     // sideways (through the bank) near the aim: this share of turnGain ...
        float sideNear = 0.08f;        // rad: ... inside this, rising to all of it ...
        float sideFar = 0.3f;          // ... outside this
        float holdLean = 0.3f;         // rad: holding the player's bank, lean at most this towards the aim
        // Keys.
        float keyIn = 3.5f;            // 1/s: a held key moves the stick this fast ...
        float keyOut = 6.0f;           // 1/s: ... and it centers this fast when let go
        float keyRollRate = 1.6f;      // rad/s: the roll key at full
        float keyRollFeedForward = 0.6f; // stick per rad/s of roll rate (at 60 m/s) ...
        float keyRollGain = 0.4f;      // ... and per rad/s of roll rate error
        float keyLevelBank = 0.25f;    // rad: keyboard flying levels the wings when let go within this bank
        float rollStopLead = 0.08f;    // s: a bank let go of is held where the roll stops (bank + rate * this)
        float keyPathGain = 1.0f;      // 1/s: keyboard flying brings the climb back to where it was let go ...
        float keyMaxClimb = 0.6f;      // rad: ... no steeper than this
        float bankIntegral = 0.6f;     // 1/s: holding a bank, aileron integral per rad of bank error
        // How hard.
        float maxG = 4.0f;             // pulls no more than this load on its own
        float minG = -1.0f;            // ... and pushes no further than this ...
        float invertedMinG = -2.0f;    // ... or this, upside down by the player's choice
        float jerk = 9.0f;             // G/s: the load it asks for changes no faster than this
        float maxAlpha = 0.16f;        // rad: nor pulls past this body angle of attack (wing panels stall ~0.26 with incidence and aileron) ...
        float zeroLiftAlpha = -0.08f;  // rad: ... (body angle of attack at zero lift, to know the G there)
        float alphaGain = 4.0f;        // 1/s: pitch rate allowed per rad short of maxAlpha
        float rollingLoad = 0.5f;      // G it holds while still rolling the lift towards an aim behind it
        // Slow, at the wing's limit: give up height to turn towards a far aim (nose-low turn).
        float starvedG = 1.3f;         // G it may pull: at this or less fully "starved", none from 1.2 G more
        float starvedOff = 0.35f;      // rad: aim at least this far off (all of it from 0.5 rad more)
        float heightGiveway = 0.6f;    // share by which the lift leans from holding the height to the turn
        // Elevator: pitch rate loop (stick per rad/s at 60 m/s, scaled with 1 / speed).
        float rateFeedForward = 0.5f;  // stick per rad/s of pitch rate asked for
        float rateGain = 1.5f;         // stick per rad/s of pitch rate error
        float rateIntegral = 3.0f;     // 1/s: integral of the same (learns the trim)
        // Ailerons.
        float rollGain = 2.2f;         // stick per rad of roll error
        float rollDamping = 0.55f;     // stick per rad/s of roll rate
        // Pushing instead of rolling over, for aims a little under the nose.
        float pushMax = 0.6f;          // rad: only for aims this close to the nose
        float pushMaxRoll = 0.6f;      // rad: ... and when that takes less roll than this
        float pushPenalty = 0.6f;      // rad of extra roll it accepts to pull instead of push
        float pushMaxBank = 0.6f;      // rad: and only with the wings within this of level (or of inverted)
        // Rudder.
        float slipGain = 4.0f;         // per rad of sideslip (coordination)
        float yawGain = 3.0f;          // for the last few degrees onto the aim ...
        float fineStart = 0.03f;       // rad: ... fully inside this ...
        float fineEnd = 0.12f;         // ... and none outside this
        float slipGiveway = 0.7f;      // ... where coordination gives way to it this much
        float yawDamping = 1.0f;
        float yawTrimRate = 0.75f;     // 1/s
        float trimCone = 0.035f;       // rad: the rudder trim learns only this close to the aim
        float holdRelease = 0.26f;     // rad: bank hold ends once the aim is this far from the path
    } gains;
    // Keys the player holds this step, -1..1: pitch + = pull (nose up), roll + = right, yaw + = right.
    struct Manual {
        float pitch = 0.0f, roll = 0.0f, yaw = 0.0f;
    };

    // Stick and rudder (pitch, roll, yaw) for this fixed step; throttle, flaps and brakes untouched.
    game::AirplaneControls fly(const State& s, glm::vec3 aim, float dt, Manual manual);
    game::AirplaneControls fly(const State& s, glm::vec3 aim, float dt) { return fly(s, aim, dt, Manual{}); }
    // Keyboard flying, no aim: the keys for every axis (see above).
    game::AirplaneControls flyKeys(const State& s, float dt, Manual manual);
    void reset() {
        m_pitchI = m_yawTrim = 0.0f;
        m_hold = m_pushing = m_inverted = false;
        m_hasPrevVelocity = m_hasPrevAim = false;
        m_load = 1.0f;
        m_nCmd = 1.0f;
        m_lastRollErr = 0.0f;
        m_aimRate = glm::vec3(0.0f);
        m_keyPitch = m_keyRoll = m_keyYaw = 0.0f;
        m_rollI = 0.0f;
        m_hasHoldGamma = false;
    }
    bool holdingBank() const { return m_hold; }

    // Debug readout of the last step.
    float lastRollError = 0.0f, lastLoad = 1.0f, lastPitchError = 0.0f, lastYawError = 0.0f, lastPitchTrim = 0.0f;
    bool lastPushing = false;

private:
    // Air data for one step.
    struct Air {
        glm::quat inv{1.0f, 0.0f, 0.0f, 0.0f}; // world to body
        glm::vec3 w{0.0f};                      // body angular velocity
        glm::vec3 upLocal{0.0f, 1.0f, 0.0f};    // world up in body space
        float speed = 0.0f, v = 20.0f;          // v: speed for the gains (at least 20 m/s)
        float alpha = 0.0f, slip = 0.0f, gamma = 0.0f, bank = 0.0f;
        float nMax = 4.0f;                      // the G it may pull now
        float steep = 0.0f;                     // 0 .. 1 as the nose nears vertical (the bank means nothing there)
    };
    Air airData(const State& s, float dt);
    void rampKeys(Manual manual, float dt);
    float keyLoad(const Air& a, float minG) const;
    float elevator(const Air& a, float n, float dt);
    float ailerons(const Air& a, float rollErr) const;
    float keyAilerons(const Air& a) const;
    float coordination(const Air& a, float slipShare = 1.0f) const;

    float m_keyPitch = 0.0f, m_keyRoll = 0.0f, m_keyYaw = 0.0f; // the keys, eased in and out
    float m_pitchI = 0.0f;     // pitch rate loop integral (the stick that holds the load)
    float m_rollI = 0.0f;      // bank hold integral
    float m_holdGamma = 0.0f;  // keyboard flying: the climb angle to hold
    bool m_hasHoldGamma = false;
    float m_yawTrim = 0.0f;
    bool m_hold = false;       // bank hold after a manual roll
    float m_holdBank = 0.0f;
    bool m_pushing = false;    // aim under the floor: push instead of rolling over
    bool m_inverted = false;   // the player rolled it upside down (pushing allowed there)
    bool m_hasPrevVelocity = false, m_hasPrevAim = false;
    glm::vec3 m_prevVelocity{0.0f};
    glm::vec3 m_prevAim{0.0f, 0.0f, -1.0f};
    glm::vec3 m_aimRate{0.0f}; // world angular velocity of the aim (filtered)
    float m_load = 1.0f;       // measured load (filtered)
    float m_nCmd = 1.0f;       // load asked for (rate limited)
    float m_lastRollErr = 0.0f;
};
