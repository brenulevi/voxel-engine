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
    // How much it tilts depends on the G it pulls: level needs cos(bank) = 1 / G, so a gentle
    // turn (low speed, low G) banks less steeply. The G comes from the measured acceleration.
    if (dt > 0.0f && m_hasPrevVelocity) {
        const glm::vec3 accel = (s.velocity - m_prevVelocity) / dt + glm::vec3(0.0f, 9.81f, 0.0f);
        const float g = glm::dot(accel, s.rotation * glm::vec3(0, 1, 0)) / 9.81f;
        m_load += (g - m_load) * std::min(1.0f, dt * 4.0f);
    }
    m_prevVelocity = s.velocity;
    m_hasPrevVelocity = true;
    const float bias = k.adaptiveWeight ? std::clamp(1.0f / std::max(m_load, 1.0f), k.weightBias, k.maxWeightBias) : k.weightBias;
    const glm::vec3 dl = d + upLocal * (bias * smooth01(0.2f, 0.8f, off)); // (none close to the aim, where it would swing the line)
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
    // Inverted it pushes with much less authority, so it tilts gently there.
    const float cb = std::cos(bank);
    const float tiltMax = cb >= 0.0f ? k.maxLiftTilt : 0.3f;
    // Upright it also accounts for the turn the current bank is already making (g tan(bank) / v):
    // so it can lean hard for a quick correction and still roll level right as the nose arrives,
    // instead of overshooting and rocking.
    const float turnRate = cb > 0.2f && speed > 20.0f ? 9.81f * std::tan(std::clamp(bank, -1.2f, 1.2f)) / speed : 0.0f;
    // The lean is sized for the speed: bank b turns the airplane at g tan(b) / v, so a gain of
    // v / (g * time) closes a small error in about that time at any speed.
    const float leanGain = k.leanTime > 0.0f ? std::max(speed, 20.0f) / (9.81f * k.leanTime) : k.liftTilt;
    const float tiltGain = cb >= 0.0f ? leanGain * (yawErr - k.liftTiltDamping * turnRate) : 0.75f * std::min(leanGain, k.liftTilt) * yawErr;
    const float tilt = manual.roll ? 0.0f : std::clamp(tiltGain * cb, -tiltMax, tiltMax);
    float rollNear = wrap(level + tilt - bank);
    if (k.nearLiftBias > 0.0f && !manual.roll) {
        // Body-frame near rule: roll a little towards the aim's side (as if putting it overhead,
        // but softened by a bias so a small offset gets a small roll), the other way round when the
        // aim is clearly below (pushing), and drift back towards level. Rolling itself moves the
        // aim towards the lift line, so this settles at once, without waiting for the heading.
        const float c = k.nearLiftBias;
        const float over = std::atan2(d.x, c + std::max(d.y, 0.0f));
        const float under = std::atan2(-d.x, c + std::max(-d.y, 0.0f));
        const float wUnder = smooth01(0.3f * c, c, -d.y);
        rollNear = wrap(glm::mix(over, under, wUnder) + k.nearLevel * wrap(level - bank));
    }

    // The far rule banks no further from level than in proportion to how far off the aim is: a
    // few degrees off gets a brisk lean and a pull, not a 90 deg roll; far off it is unlimited.
    float rollFarCapped = rollFar;
    if (k.bankPerOff > 0.0f) {
        const float cap = k.bankPerOff * off;
        rollFarCapped = wrap(level + std::clamp(wrap(bank + rollFar - level), -cap, cap) - bank);
    }

    // Blend: far rule once the aim is clearly off the nose (wider while holding a bank).
    const float far = hold ? smooth01(k.holdRelease * 0.6f, k.holdRelease, off - std::abs(alpha))
                           : smooth01(k.nearStart, k.nearEnd, off);
    const float rollErr = far > 0.999f ? rollFarCapped : far < 0.001f ? rollNear : wrap(rollNear + far * wrap(rollFarCapped - rollNear));

    // Stick: bring the aim onto the nose in the plane of symmetry. Near the aim, inverted or holding
    // a bank, it puts the flight path there instead (the nose rides alpha high, so level stays level).
    float pitchErr = pitchErrNose;
    if ((hold || m_inverted) && speed > 20.0f) pitchErr += alpha * (1.0f - far);
    float pull = k.pitchGain * pitchErr;
    // Roll first, pull second: while the aim is still well off the lift line only light stick.
    const float gate = hold ? 1.0f : 1.0f - smooth01(k.rollGateStart, k.rollGateEnd, std::abs(rollErr) * far);
    // While it rolls, the stick only holds the flight path (level, or the aim's climb or dive
    // when that is gentle) against the lift it loses to the bank, instead of pulling the nose up
    // half way through the roll. Past a steep bank pulling would only turn, so then just light stick.
    float rollingStick = std::clamp(pull, -k.rollingPull, k.rollingPull);
    if (!m_pushing && cb > 0.2f && speed > 20.0f && k.pathHold > 0.0f) {
        const float gamma = std::asin(std::clamp(s.velocity.y / speed, -1.0f, 1.0f));
        const float gammaAim = std::clamp(std::asin(std::clamp(glm::normalize(aim).y, -1.0f, 1.0f)), -0.3f, 0.3f);
        rollingStick = std::clamp(k.pathHold * (gammaAim - gamma) / cb, -k.rollingPull, 0.6f);
    }
    pull = glm::mix(rollingStick, pull, gate);

    // Near the aim an integral learns the steady stick and rudder that hold the nose on it
    // (much more of it inverted). It bleeds away during big maneuvers.
    const bool near = far < 0.5f && !manual.roll && !manual.pitch;
    // (Only right at the aim, or it winds up and overshoots; measured on the path when that is
    // what it flies, so inverted, where the nose rides high, it still learns.)
    // Holding a bank or inverted it needs far more steady stick, so it learns over a wider cone.
    const float cone = hold || m_inverted ? 0.2f : k.trimCone;
    const bool trimNear = near && std::abs(pitchErr) < cone && std::abs(yawErr) < cone;
    const float leak = near ? 1.0f : std::exp(-dt * 2.0f);
    m_pitchTrim = std::clamp(m_pitchTrim * leak + (trimNear ? k.trimRate * pitchErr * dt : 0.0f), -0.9f, 0.9f);
    m_yawTrim = std::clamp(m_yawTrim * leak + (trimNear ? k.yawTrimRate * yawErr * dt : 0.0f), -0.3f, 0.3f);

    // Damping acts on the rates beyond those of the turn the bank is making (a banked turn yaws
    // and pitches the airplane steadily; plain rate damping would fight every turn).
    const float pitchRateBeyond = w.x - turnRate * std::sin(bank);
    const float yawRateBeyond = w.y + turnRate * cb;
    c.pitch = std::clamp(pull + m_pitchTrim - k.pitchDamping * pitchRateBeyond, -1.0f, 1.0f);
    c.pitch = std::min(c.pitch, (k.maxAlpha - alpha) * 8.0f);  // never pulls into a stall by itself
    c.pitch = std::max(c.pitch, (-k.maxAlpha - alpha) * 8.0f); // nor pushes into one
    c.roll = std::clamp(k.rollGain * rollErr - k.rollDamping * -w.z, -1.0f, 1.0f);
    // Rudder: coordinate (cancel sideslip); point the nose with it only for the last few degrees.
    const float fine = 1.0f - smooth01(hold ? 0.1f : k.fineStart, hold ? 0.3f : k.fineEnd, off);
    // (Coordination gives way to the rudder there, or the two would just cancel.)
    c.yaw = std::clamp((1.0f - k.fineSlipGiveway * fine) * k.slipGain * slip + fine * k.yawGain * yawErr + m_yawTrim + k.yawDamping * yawRateBeyond, -1.0f, 1.0f);

    lastRollError = rollErr;
    lastPullGate = gate;
    lastPitchError = pitchErr;
    lastYawError = yawErr;
    lastPitchTrim = m_pitchTrim;
    lastPushing = m_pushing;
    return c;
}
