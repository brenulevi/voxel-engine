#include "MouseAimPilot.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr float kPi = 3.14159265f;
constexpr float kG = 9.81f;
float smooth01(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
float wrap(float a) { return std::remainder(a, 2.0f * kPi); }
} // namespace

// --- Shared pieces -------------------------------------------------------------------------------

MouseAimPilot::Air MouseAimPilot::airData(const State& s, float dt) {
    Air a;
    a.inv = glm::inverse(s.rotation);
    a.w = s.angularVelocity;
    const glm::vec3 airBody = a.inv * -s.velocity;
    a.speed = glm::length(s.velocity);
    a.v = std::max(a.speed, 20.0f); // (for the gains: on the runway it barely matters)
    a.alpha = a.speed > 5.0f ? std::atan2(airBody.y, airBody.z) : 0.0f;
    a.slip = a.speed > 5.0f ? std::asin(std::clamp(-airBody.x / a.speed, -1.0f, 1.0f)) : 0.0f; // + = drifting right of the nose (needs right rudder)
    a.gamma = a.speed > 5.0f ? std::asin(std::clamp(s.velocity.y / a.speed, -1.0f, 1.0f)) : 0.0f;
    a.upLocal = a.inv * glm::vec3(0, 1, 0); // world up seen from the cockpit
    a.bank = -std::atan2(a.upLocal.x, a.upLocal.y); // + = right wing down
    a.steep = smooth01(0.85f, 0.97f, std::abs(a.upLocal.z)); // (the nose's share of up is -upLocal.z)
    // Measured load along the lift line (filtered).
    if (dt > 0.0f && m_hasPrevVelocity) {
        const glm::vec3 accel = (s.velocity - m_prevVelocity) / dt + glm::vec3(0.0f, kG, 0.0f);
        const float g = glm::dot(accel, s.rotation * glm::vec3(0, 1, 0)) / kG;
        m_load += (g - m_load) * std::min(1.0f, dt * 6.0f);
    }
    m_prevVelocity = s.velocity;
    m_hasPrevVelocity = true;
    // The G it may pull: maxG, and what the wing makes at maxAlpha (scaled from the load it makes now
    // at this angle of attack).
    a.nMax = gains.maxG;
    if (a.alpha - gains.zeroLiftAlpha > 0.03f && m_load > 0.5f)
        a.nMax = std::min(a.nMax, std::max(m_load * (gains.maxAlpha - gains.zeroLiftAlpha) / (a.alpha - gains.zeroLiftAlpha), 1.2f));
    return a;
}

void MouseAimPilot::rampKeys(Manual manual, float dt) {
    // Keys move the stick like a hand would: in over a few tenths of a second, back a little faster.
    auto ramp = [&](float& x, float target) {
        const float rate = std::abs(target) > std::abs(x) && target * x >= 0.0f ? gains.keyIn : gains.keyOut;
        x += std::clamp(target - x, -rate * dt, rate * dt);
    };
    ramp(m_keyPitch, std::clamp(manual.pitch, -1.0f, 1.0f));
    ramp(m_keyRoll, std::clamp(manual.roll, -1.0f, 1.0f));
    ramp(m_keyYaw, std::clamp(manual.yaw, -1.0f, 1.0f));
}

// The load a pitch key asks for: from the one that holds the flight path (level in a level turn,
// the same climb or dive as when the key was let go) towards the most it may pull or push.
float MouseAimPilot::keyLoad(const Air& a, float minG) const {
    const float cb = std::cos(a.bank);
    // cos(gamma) / cos(bank) holds the path in a bank (plus a little to bring it back to the climb it
    // was left at); through knife edge (no lift helps there) it runs smoothly to zero and on to
    // pushing upside down.
    const float back = a.v * gains.keyPathGain * (m_holdGamma - a.gamma) / kG;
    const float hold = (std::cos(a.gamma) + back) * cb / std::max(cb * cb, 0.25f);
    const float k = m_keyPitch;
    return k >= 0.0f ? hold + k * (a.nMax - hold) : hold + k * (hold - minG);
}

// Elevator for a load: a pitch rate loop. The load is v q / g plus the weight's share along the
// lift line. Near maxAlpha the pitch rate asked for is held back to what keeps the angle of attack
// there (it rises with the pitch rate beyond the flight path's), so it pulls right up to it, not past.
float MouseAimPilot::elevator(const Air& a, float n, float dt) {
    const Gains& k = gains;
    // The load asked for eases in (no yank).
    m_nCmd += std::clamp(n - m_nCmd, -k.jerk * dt, k.jerk * dt);
    float qCmd = kG * (m_nCmd - a.upLocal.y) / a.v;
    if (a.speed > 20.0f) qCmd = std::clamp(qCmd, a.w.x + k.alphaGain * (-k.maxAlpha - a.alpha), a.w.x + k.alphaGain * (k.maxAlpha - a.alpha));
    const float qErr = qCmd - a.w.x;
    // The stick a pitch rate takes goes as 1 / v (the load goes as v^2 times the stick, the rate as
    // the load / v): a feed-forward of that, the loop for the rest and the integral for the trim.
    const float sched = std::clamp(60.0f / a.v, 0.4f, 2.5f);
    const float pitch = m_pitchI + sched * (k.rateFeedForward * qCmd + k.rateGain * qErr);
    // (And a backstop: never far past maxAlpha, whatever the loop wants.)
    const float hiAlpha = (k.maxAlpha + 0.04f - a.alpha) * 8.0f, loAlpha = (-k.maxAlpha - 0.04f - a.alpha) * 8.0f;
    const float limited = std::clamp(std::clamp(pitch, loAlpha, hiAlpha), -1.0f, 1.0f);
    // The integral learns only while the stick is free (no wind-up against a limit).
    if (limited == pitch || (pitch > limited) != (qErr > 0.0f))
        m_pitchI = std::clamp(m_pitchI + sched * k.rateIntegral * qErr * dt, -1.0f, 1.0f);
    lastLoad = m_nCmd;
    lastPitchTrim = m_pitchI;
    return limited;
}

// Ailerons: towards a bank (roll error), or at a roll rate the roll key asks for. They roll faster
// the faster it flies, so both are scaled by 1 / speed: the same roll response at any speed.
float MouseAimPilot::ailerons(const Air& a, float rollErr) const {
    const float sched = std::clamp(60.0f / a.v, 0.6f, 1.6f);
    return std::clamp(sched * (gains.rollGain * rollErr - gains.rollDamping * -a.w.z), -1.0f, 1.0f);
}
float MouseAimPilot::keyAilerons(const Air& a) const {
    const float sched = std::clamp(60.0f / a.v, 0.6f, 1.6f);
    const float pCmd = m_keyRoll * gains.keyRollRate, p = -a.w.z;
    return std::clamp(sched * (gains.keyRollFeedForward * pCmd + gains.keyRollGain * (pCmd - p)), -1.0f, 1.0f);
}

// Rudder that keeps the airplane coordinated (no sideslip), damping the yaw beyond the turn the bank
// makes (g tan(bank) / v); the rudder key on top, coordination giving way while it is held.
float MouseAimPilot::coordination(const Air& a, float slipShare) const {
    const float cb = std::cos(a.bank);
    const float turnRate = cb > 0.2f && a.speed > 20.0f ? kG * std::tan(std::clamp(a.bank, -1.2f, 1.2f)) / a.speed : 0.0f;
    return slipShare * gains.slipGain * a.slip + gains.yawDamping * (a.w.y + turnRate * cb);
}

// --- Mouse aim -----------------------------------------------------------------------------------

game::AirplaneControls MouseAimPilot::fly(const State& s, glm::vec3 aim, float dt, Manual manual) {
    const Gains& k = gains;
    game::AirplaneControls c;
    rampKeys(manual, dt);
    const bool keyPitch = std::abs(m_keyPitch) > 0.01f, keyRoll = std::abs(m_keyRoll) > 0.01f;
    const Air a = airData(s, dt);
    m_holdGamma = a.gamma; // (the aim says where to go: nothing to hold)
    m_hasHoldGamma = false;
    const glm::quat& inv = a.inv;
    const glm::vec3& w = a.w;
    const float speed = a.speed, alpha = a.alpha, bank = a.bank;
    const glm::vec3& upLocal = a.upLocal;
    const glm::vec2 up2(upLocal.x, upLocal.y); // the up that matters across the nose

    const glm::vec3 aimN = glm::normalize(aim);
    const glm::vec3 d = glm::normalize(inv * aimN);             // aim in body space (-Z = nose)
    const float off = std::acos(std::clamp(-d.z, -1.0f, 1.0f)); // angle between nose and aim

    // How fast the aim itself moves (world, filtered).
    if (dt > 0.0f && m_hasPrevAim) {
        glm::vec3 rate = glm::cross(m_prevAim, aimN) / dt;
        // A jump (a new target, a respawn) is not a motion to follow.
        if (glm::dot(m_prevAim, aimN) < std::cos(0.1f)) rate = glm::vec3(0.0f);
        const float r = glm::length(rate);
        if (r > 3.0f) rate *= 3.0f / r;
        m_aimRate += (rate - m_aimRate) * std::min(1.0f, dt / 0.08f);
    }
    m_prevAim = aimN;
    m_hasPrevAim = true;

    // Aim errors in the airplane's own frame: above the nose (stick) and right of it (rudder).
    const float pitchErr = std::atan2(d.y, std::max(-d.z, 0.05f));
    const float yawErr = std::atan2(d.x, std::max(-d.z, 0.05f));

    // Bank hold: the player rolled by hand, so keep their bank while the aim stays near the nose.
    // (Nose near vertical the bank means nothing and flips as it goes over: it follows it there.)
    if (keyRoll || (m_hold && a.steep > 0.5f)) {
        m_hold = true;
        m_holdBank = wrap(bank + -w.z * k.rollStopLead); // (where the roll will stop)
    } else if (m_hold && off - std::abs(alpha) > k.holdRelease) { // (the nose rides alpha off the path)
        m_hold = false;
    }
    const bool hold = m_hold || keyRoll;
    if (keyRoll) m_inverted = std::abs(bank) > 1.92f;
    else if (std::abs(bank) < 1.22f) m_inverted = false;

    // 1. How the nose should swing, across the nose (x right, y up), rad/s.
    const glm::vec2 across(d.x, d.y);
    const float acrossLen = glm::length(across);
    // (Straight behind there is no direction to it: over the top.)
    const glm::vec2 toAim = acrossLen > 1e-4f ? across / acrossLen : glm::vec2(0.0f, 1.0f);
    const glm::vec2 noseRate(-w.y, w.x);
    glm::vec2 aimRate(0.0f);
    {
        const glm::vec3 m = inv * glm::cross(m_aimRate, aimN); // the aim's motion, seen from the cockpit
        aimRate = glm::vec2(m.x, m.y) * k.aimLead * (1.0f - smooth01(0.3f, 0.8f, off));
    }
    // Sideways the nose only swings as fast as the bank can be changed (a slow loop through the
    // ailerons; the rudder takes the last degrees), so near the aim that gain is gentler.
    const float sideGain = glm::mix(k.sideGainNear, 1.0f, smooth01(k.sideNear, k.sideFar, off));
    const glm::vec2 err = k.turnGain * off * toAim;
    // Damping acts on how fast the nose closes on the aim, not on its swing across that line (in a
    // banked turn that would tilt the wanted lift down and cost G). Sideways the nose also swings on
    // the rudder: damping that through the bank would fight it.
    const float closing = glm::dot(noseRate - aimRate, toAim);
    const glm::vec2 damp = glm::vec2(k.sideDamping, k.rateDamping) * closing * toAim;
    const glm::vec2 swing = glm::vec2(err.x * sideGain, err.y) + aimRate - damp;

    // 2. The lift that makes that swing and carries the weight, within the G it may pull: the
    // weight first, the turn gets what is left. But slow, at the wing's limit (little G to spare
    // over the weight), weight first leaves next to nothing for the turn: the wings stay almost
    // level and a far aim is never reached, the airplane hanging at maxAlpha. There, with the aim
    // well off the nose, the lift leans towards the aim instead (a nose-low turn: it gives up height
    // and so gains the speed, and the G, to turn with).
    const glm::vec2 weight = kG * up2;
    const glm::vec2 turn = speed * swing;
    const float starved = (1.0f - smooth01(k.starvedG, k.starvedG + 1.2f, a.nMax)) * smooth01(k.starvedOff, k.starvedOff + 0.5f, off);
    auto capped = [&](float n, bool giveway) {
        const float cap = n * kG;
        const glm::vec2 lift = weight + turn;
        if (glm::dot(lift, lift) <= cap * cap) return lift;
        const float a2 = glm::dot(turn, turn), b = glm::dot(weight, turn), c0 = glm::dot(weight, weight) - cap * cap;
        glm::vec2 l;
        if (a2 < 1e-6f || c0 > 0.0f) l = weight * (cap / std::max(glm::length(weight), 1e-3f));
        else l = weight + turn * std::clamp((-b + std::sqrt(std::max(b * b - a2 * c0, 0.0f))) / a2, 0.0f, 1.0f);
        const float s = giveway ? k.heightGiveway * starved : 0.0f;
        if (s <= 0.0f || a2 < 1e-6f) return l;
        const glm::vec2 dir = glm::mix(l / std::max(glm::length(l), 1e-3f), turn / std::sqrt(a2), s);
        return dir * (cap / std::max(glm::length(dir), 1e-3f));
    };

    // 5. Pull (lift overhead) or, for an aim a little under the nose, push (lift under the floor).
    // Pushing is for putting the nose down a little, upright, or upside down when the player rolled
    // it there; never for turning. A little hysteresis keeps it from flipping between the two.
    // Only with the wings about level (or about upside down): banked over, an aim across the turn
    // lies "under the floor" too, and pushing there rolls the wrong way, over the top and down.
    const bool wasPushing = m_pushing;
    {
        const glm::vec2 l = weight + turn;
        const float rollPull = std::atan2(l.x, l.y), rollPush = std::atan2(-l.x, -l.y);
        const float level = k.pushMaxBank + (m_pushing ? 0.2f : 0.0f);
        const bool wingsLevel = std::abs(bank) < level || (m_inverted && std::abs(bank) > kPi - level);
        const bool allowed = wingsLevel && off < k.pushMax + (m_pushing ? 0.1f : 0.0f) &&
                             std::abs(rollPush) < k.pushMaxRoll + (m_pushing ? 0.2f : 0.0f);
        m_pushing = allowed && std::abs(rollPush) + k.pushPenalty + (m_pushing ? -0.2f : 0.2f) < std::abs(rollPull);
    }
    // Upside down by the player's choice it may push harder (it has to, to hold the height there).
    const float minG = hold || m_inverted ? k.invertedMinG : k.minG;
    const glm::vec2 lift = m_pushing ? capped(-minG, false) : capped(a.nMax, !hold);
    const float liftLen = glm::length(lift);

    // 3. Roll the lift line onto it (or the floor, pushing). With next to no lift wanted (a push
    // over to zero G) there is nothing to roll for. Close to half a turn either way, keep rolling the
    // way it was going instead of flipping.
    float rollErr;
    if (hold) {
        // The player's bank, leaning a little towards a sideways error (the other way upside down,
        // where the lift points the other way).
        const float lean = keyRoll ? 0.0f : std::clamp(lift.x / kG, -k.holdLean, k.holdLean) * (std::cos(m_holdBank) >= 0.0f ? 1.0f : -1.0f);
        rollErr = wrap(m_holdBank + lean - bank) * (1.0f - a.steep); // (steep: only damps the roll rate)
    } else {
        rollErr = m_pushing ? std::atan2(-lift.x, -lift.y) : std::atan2(lift.x, lift.y);
        // (The way it was going is only that while it rolls for the same thing: from push to pull
        // the target line turns over by half a turn, and the old direction means nothing. Nor is it
        // when the last error was small: settled in a left turn with the aim swung over to the right,
        // the roll right through level is the way, not on over the top.)
        if (m_pushing == wasPushing && std::abs(rollErr) > 2.6f && std::abs(m_lastRollErr) > 2.0f && rollErr * m_lastRollErr < 0.0f)
            rollErr += rollErr < 0.0f ? 2.0f * kPi : -2.0f * kPi;
        rollErr *= smooth01(0.05f * kG, 0.3f * kG, liftLen);
    }
    m_lastRollErr = rollErr;

    // 4. The load along the lift line: the wanted lift's share along it. While still banked over
    // (upright) no more than holds the height the wanted lift asks for, so rolling into a turn does
    // not climb; while rolling towards an aim behind the lift line, a light pull, not a push.
    // (The lift's share of up is n up.y, in G; the wanted lift's is lift . up.) Holding the
    // player's bank, it makes that height-holding load: a level turn at the bank they left.
    float n = lift.y / kG;
    if (!m_pushing && upLocal.y > 0.25f) {
        const float level = glm::dot(lift, up2) / (kG * upLocal.y);
        n = hold ? std::max(n, level) : level > 0.0f ? std::min(n, level) : n;
    }
    if (!m_pushing && !hold) n = std::max(n, glm::mix(minG, k.rollingLoad, smooth01(0.4f, 1.0f, std::abs(rollErr))));
    n = std::clamp(n, minG, m_pushing ? std::max(-minG, 1.0f) : a.nMax);
    // A pitch key held: the load it asks for instead (the aim takes over again when it is let go).
    if (keyPitch) n = std::clamp(keyLoad(a, minG), minG, a.nMax);
    c.pitch = elevator(a, n, dt);
    // (Holding a bank, a slow integral takes out the drift of the airplane's own roll stability.)
    if (hold && !keyRoll && a.steep < 0.5f) m_rollI = std::clamp(m_rollI + k.bankIntegral * rollErr * dt, -0.3f, 0.3f);
    else if (!hold || keyRoll) m_rollI *= std::exp(-dt * 3.0f);
    c.roll = keyRoll ? keyAilerons(a) : std::clamp(ailerons(a, rollErr) + m_rollI, -1.0f, 1.0f);

    // 6. Rudder: coordination, and the last few degrees onto the aim. Near the aim coordination
    // gives way to it: small corrections are a quick flat yaw, as in War Thunder, instead of a slow
    // bank-and-turn that the slip term would otherwise insist on.
    const float fine = 1.0f - smooth01(hold ? 0.1f : k.fineStart, hold ? 0.3f : k.fineEnd, off);
    const bool near = off < 0.3f && !keyRoll && !keyPitch;
    const bool trimNear = near && std::abs(pitchErr) < k.trimCone && std::abs(yawErr) < k.trimCone;
    const float leak = near ? 1.0f : std::exp(-dt * 2.0f);
    m_yawTrim = std::clamp(m_yawTrim * leak + (trimNear ? k.yawTrimRate * yawErr * dt : 0.0f), -0.3f, 0.3f);
    const float autoYaw = coordination(a, 1.0f - k.slipGiveway * fine) + fine * k.yawGain * yawErr + m_yawTrim;
    c.yaw = std::clamp(autoYaw * (1.0f - std::abs(m_keyYaw)) + m_keyYaw, -1.0f, 1.0f);

    lastRollError = rollErr;
    lastPitchError = pitchErr;
    lastYawError = yawErr;
    lastPushing = m_pushing;
    return c;
}

// --- Keyboard flying -----------------------------------------------------------------------------

game::AirplaneControls MouseAimPilot::flyKeys(const State& s, float dt, Manual manual) {
    const Gains& k = gains;
    game::AirplaneControls c;
    rampKeys(manual, dt);
    const Air a = airData(s, dt);
    m_hasPrevAim = false; // (no aim to follow: start afresh when mouse aim comes back)
    m_pushing = false;
    const bool keyRoll = std::abs(m_keyRoll) > 0.01f;
    // (Nose near vertical the bank means nothing and flips as it goes over: it follows it there.)
    if (keyRoll || !m_hold || a.steep > 0.5f) {
        m_hold = true;
        m_holdBank = wrap(a.bank + -a.w.z * k.rollStopLead); // (where the roll will stop)
    }
    m_inverted = std::abs(a.bank) > 1.92f || (m_inverted && std::abs(a.bank) > 1.22f);
    // Pitch: hold the flight path (the climb or dive it was left at, no steeper than keyMaxClimb, so
    // it never hangs on its propeller), or the load the key asks for.
    if (std::abs(m_keyPitch) > 0.01f || !m_hasHoldGamma) m_holdGamma = std::clamp(a.gamma, -k.keyMaxClimb, k.keyMaxClimb);
    m_hasHoldGamma = true;
    const float minG = m_inverted ? k.invertedMinG : k.minG;
    c.pitch = elevator(a, std::clamp(keyLoad(a, minG), minG, a.nMax), dt);
    // Roll: at the rate the key asks for; let go, it keeps the bank (and levels the wings when they
    // are nearly level, so flying straight takes no fiddling). A slow integral takes out the drift the
    // airplane's own roll stability would make.
    if (!keyRoll && std::abs(m_holdBank) < k.keyLevelBank) m_holdBank = 0.0f;
    const float rollErr = wrap(m_holdBank - a.bank) * (1.0f - a.steep); // (steep: only damps the roll rate)
    if (keyRoll) m_rollI = 0.0f;
    else if (a.steep < 0.5f) m_rollI = std::clamp(m_rollI + k.bankIntegral * rollErr * dt, -0.3f, 0.3f);
    c.roll = keyRoll ? keyAilerons(a) : std::clamp(ailerons(a, rollErr) + m_rollI, -1.0f, 1.0f);
    // Rudder: coordinated, the key on top.
    c.yaw = std::clamp(coordination(a) * (1.0f - std::abs(m_keyYaw)) + m_keyYaw, -1.0f, 1.0f);
    lastRollError = wrap(m_holdBank - a.bank);
    lastPitchError = lastYawError = 0.0f;
    lastPushing = false;
    return c;
}
