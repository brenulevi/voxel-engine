#include "MouseAimPilot.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr float kPi = 3.14159265f;
float smooth01(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
float wrap(float a) { return std::remainder(a, 2.0f * kPi); }
} // namespace

game::AirplaneControls MouseAimPilot::fly(const State& s, glm::vec3 aim, float dt, Manual manual) {
    const Gains& k = gains;
    game::AirplaneControls c;
    const glm::quat inv = glm::inverse(s.rotation);
    const glm::vec3 w = s.angularVelocity;
    const glm::vec3 d = glm::normalize(inv * glm::normalize(aim)); // aim in body space (-Z = nose)
    const float off = std::acos(std::clamp(-d.z, -1.0f, 1.0f));   // angle between nose and aim

    // Air data from the current velocity.
    const glm::vec3 airBody = inv * -s.velocity;
    const float speed = glm::length(s.velocity);
    const float alpha = speed > 5.0f ? std::atan2(airBody.y, airBody.z) : 0.0f;
    const float slip = speed > 5.0f ? std::asin(std::clamp(-airBody.x / speed, -1.0f, 1.0f)) : 0.0f; // + = drifting right of the nose (needs right rudder)

    // Current bank (+ = right wing down).
    const glm::vec3 upLocal = inv * glm::vec3(0, 1, 0);
    const float bank = -std::atan2(upLocal.x, upLocal.y);

    // Aim errors in the airplane's own frame: above the nose (stick) and right of it (rudder).
    const float pitchErrNose = std::atan2(d.y, std::max(-d.z, 0.05f));
    const float yawErr = std::atan2(d.x, std::max(-d.z, 0.05f));

    // Bank hold: the player rolled by hand, so keep their bank while the aim stays near the nose.
    if (manual.roll) {
        m_hold = true;
        m_holdBank = bank;
    } else if (m_hold && off - std::abs(alpha) > k.holdRelease) { // (the nose rides alpha off the path)
        m_hold = false;
    }
    const bool hold = m_hold || manual.roll;

    // 1. Far: roll the aim onto the lift line, the shortest way. Overhead means pull; under the
    // floor means push, which it only does for close aims below the floor (negative G is weak). A little hysteresis keeps it from flipping between the two.
    // The lift line also carries the airplane's weight, so it aims the lift a little above the aim
    // (by the world's up, seen from the cockpit): a hard turn then banks a touch less than 90 deg
    // and holds its height instead of letting the nose sag.
    const glm::vec3 dl = d + upLocal * (k.weightBias * smooth01(0.2f, 0.8f, off)); // (none close to the aim, where it would swing the line)
    const float rollOver = std::atan2(dl.x, dl.y);   // roll that puts the aim overhead
    const float rollUnder = std::atan2(-d.x, -d.y);  // roll that puts it under the floor
    {
        const float costOver = std::abs(rollOver);
        const float costUnder = std::abs(rollUnder) + k.pushPenalty + (m_pushing ? -0.2f : 0.2f);
        // Pushing is for putting the nose down onto an aim that is already roughly below the floor,
        // never for turning: so only with a small roll.
        m_pushing = off < k.pushMax + (m_pushing ? 0.1f : 0.0f) && std::abs(rollUnder) < k.pushMaxRoll && costUnder < costOver;
    }
    const float rollFar = m_pushing ? rollUnder : rollOver;

    // 2. Near: level the wings, or hold the player's bank. Upright, unless the player rolled it
    // upside down: then it stays inverted until it comes upright again (a split-S it flew by itself
    // ends upright). Tilt the lift a little towards the aim (the other way round when inverted,
    // because the lift then points the other way) so small sideways errors turn the airplane.
    if (manual.roll) m_inverted = std::abs(bank) > 1.92f;
    else if (std::abs(bank) < 1.22f) m_inverted = false;
    const float level = hold ? m_holdBank : (m_inverted ? (bank >= 0.0f ? kPi : -kPi) : 0.0f);
    // (With a lead on how fast the sideways error grows, so following a moving aim settles into a
    // steady bank instead of hunting.)
    const float yawRate = m_hasPrev && dt > 0.0f ? (yawErr - m_prevYawErr) / dt : 0.0f;
    m_yawErrRate += (std::clamp(yawRate, -3.0f, 3.0f) - m_yawErrRate) * (1.0f - std::exp(-dt * 10.0f));
    m_prevYawErr = yawErr;
    m_hasPrev = true;
    // Inverted it pushes with much less authority, so it tilts gently there.
    const float cb = std::cos(bank);
    const float tiltMax = cb >= 0.0f ? k.maxLiftTilt : 0.3f;
    const float tiltGain = cb >= 0.0f ? k.liftTilt * (yawErr + k.liftTiltLead * m_yawErrRate) : 0.5f * k.liftTilt * yawErr;
    const float tilt = manual.roll ? 0.0f : std::clamp(tiltGain * cb, -tiltMax, tiltMax);
    const float rollNear = wrap(level + tilt - bank);

    // Blend: far rule once the aim is clearly off the nose (wider while holding a bank).
    const float far = hold ? smooth01(k.holdRelease * 0.6f, k.holdRelease, off - std::abs(alpha))
                           : smooth01(k.nearStart, k.nearEnd, off);
    const float rollErr = far > 0.999f ? rollFar : far < 0.001f ? rollNear : wrap(rollNear + far * wrap(rollFar - rollNear));

    // Stick: bring the aim onto the nose in the plane of symmetry. Near the aim, inverted or holding
    // a bank, it puts the flight path there instead (the nose rides alpha high, so level stays level).
    float pitchErr = pitchErrNose;
    if ((hold || m_inverted) && speed > 20.0f) pitchErr += alpha * (1.0f - far);
    float pull = k.pitchGain * pitchErr;
    // Roll first, pull second: while the aim is still well off the lift line only light stick.
    const float gate = hold ? 1.0f : 1.0f - smooth01(k.rollGateStart, k.rollGateEnd, std::abs(rollErr) * far);
    pull = glm::mix(std::clamp(pull, -k.rollingPull, k.rollingPull), pull, gate);

    // Near the aim an integral learns the steady stick and rudder that hold the nose on it
    // (much more of it inverted). It bleeds away during big maneuvers.
    const bool near = far < 0.5f && !manual.roll && !manual.pitch;
    const float leak = near ? 1.0f : std::exp(-dt * 2.0f);
    m_pitchTrim = std::clamp(m_pitchTrim * leak + (near ? k.trimRate * pitchErr * dt : 0.0f), -0.9f, 0.9f);
    m_yawTrim = std::clamp(m_yawTrim * leak + (near ? 0.5f * k.trimRate * yawErr * dt : 0.0f), -0.3f, 0.3f);

    c.pitch = std::clamp(pull + m_pitchTrim - k.pitchDamping * w.x, -1.0f, 1.0f);
    c.pitch = std::min(c.pitch, (k.maxAlpha - alpha) * 8.0f);  // never pulls into a stall by itself
    c.pitch = std::max(c.pitch, (-k.maxAlpha - alpha) * 8.0f); // nor pushes into one
    c.roll = std::clamp(k.rollGain * rollErr - k.rollDamping * -w.z, -1.0f, 1.0f);
    // Rudder: coordinate (cancel sideslip); point the nose with it only for the last few degrees.
    const float fine = 1.0f - smooth01(hold ? 0.1f : 0.03f, hold ? 0.3f : 0.12f, off);
    c.yaw = std::clamp(k.slipGain * slip + fine * k.yawGain * yawErr + m_yawTrim + k.yawDamping * w.y, -1.0f, 1.0f);

    lastRollError = rollErr;
    lastPullGate = gate;
    lastPitchError = pitchErr;
    lastYawError = yawErr;
    lastPitchTrim = m_pitchTrim;
    lastPushing = m_pushing;
    return c;
}
