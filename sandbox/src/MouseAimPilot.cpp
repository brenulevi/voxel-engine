#include "MouseAimPilot.h"
#include <algorithm>
#include <cmath>

namespace {
float smooth01(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

voxel::AirplaneControls MouseAimPilot::fly(const State& s, glm::vec3 aim, float dt) {
    const Gains& k = gains;
    voxel::AirplaneControls c;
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

    // Heading error between nose and aim in the world horizontal plane (+ = aim to the right).
    const glm::vec3 noseW = s.rotation * glm::vec3(0, 0, -1), aimW = glm::normalize(aim);
    const glm::vec2 nf(noseW.x, noseW.z), af(aimW.x, aimW.z);
    float headingErr = 0.0f;
    if (glm::dot(nf, nf) > 1e-4f && glm::dot(af, af) > 1e-4f)
        headingErr = std::atan2(nf.x * af.y - nf.y * af.x, glm::dot(nf, af));
    const float flat = std::min(glm::length(nf), glm::length(af)); // heading means little near vertical

    // Desired bank. Small errors: a coordinated turn banked in proportion to the heading error
    // (wings level when the heading matches). Big errors: roll until the aim is straight above the
    // cockpit, so pulling the stick swings the nose right onto it.
    const float turnBank = std::clamp(k.bankPerHeading * headingErr * smooth01(0.1f, 0.4f, flat), -k.maxBank, k.maxBank);
    float overheadErr = std::atan2(d.x, d.y);                         // roll that puts the aim overhead
    if (d.y < 0.0f && off < 1.1f) overheadErr = std::atan2(d.x, 0.35f); // small dives: push, don't roll inverted
    const float maxBank = off > 1.6f ? 1.6f : k.maxBank;
    const float overheadBank = std::clamp(bank + overheadErr, -maxBank, maxBank);
    const float big = smooth01(0.25f, 0.8f, off);

    // Turning (the aim is mostly to the side): bank to turn, and pull only to hold the nose at the
    // aim's height above the horizon, like a pilot flying a level or climbing turn. Vertical
    // maneuvers (the aim mostly above or below): roll it overhead and pull to it.
    const float noseElev = std::asin(std::clamp(noseW.y, -1.0f, 1.0f));
    const float elevErr = std::asin(std::clamp(aimW.y, -1.0f, 1.0f)) - noseElev;
    const float elevRate = m_hasPrev && dt > 0.0f ? (noseElev - m_prevElev) / dt : 0.0f;
    m_prevElev = noseElev;
    m_hasPrev = true;
    const float turning = smooth01(0.06f, 0.2f, std::abs(headingErr) * flat) * (1.0f - smooth01(0.35f, 0.8f, std::abs(elevErr)));

    float bankErr = glm::mix(glm::mix(turnBank, overheadBank, big), turnBank, turning) - bank;
    bankErr = std::remainder(bankErr, 6.2831853f);

    // Pitch error: the aim's angle above the nose in the airplane's plane of symmetry.
    const float pitchErr = std::atan2(d.y, std::max(-d.z, 0.05f));
    const float pullPlane = k.pitchGain * pitchErr;
    // In a bank only cos(bank) of the pull lifts the nose, so pull that much harder; an integral
    // finds the extra back pressure a level turn needs.
    const float cosBank = std::max(std::cos(bank), 0.35f);
    if (turning > 0.5f) m_turnPull = std::clamp(m_turnPull + k.turnHoldI * elevErr * dt, -0.3f, 0.5f);
    else m_turnPull *= std::exp(-dt * 1.5f);
    const float pullTurn = (k.elevGain * elevErr - k.elevDamping * elevRate) / cosBank + m_turnPull;
    float pull = glm::mix(pullPlane, pullTurn, turning);

    // Only pull hard once the wings are where they should be; while rolling, hold light back
    // pressure (or push, for a dive) so the nose doesn't just rise.
    const float gate = 1.0f - smooth01(k.rollGateStart, k.rollGateEnd, std::abs(bankErr));
    pull = glm::mix(std::clamp(pull, -k.rollingPull, k.rollingPull), pull, gate);

    // Near the aim an integral learns the steady stick and rudder that keep the nose on it.
    const bool near = off < 0.06f;
    const float leak = near ? 1.0f : std::exp(-dt * 2.0f);
    m_pitchTrim = std::clamp(m_pitchTrim * leak + (near ? k.trimRate * k.pitchGain * pitchErr * dt : 0.0f), -0.4f, 0.4f);
    const float yawErr = std::atan2(d.x, std::max(-d.z, 0.05f));
    m_yawTrim = std::clamp(m_yawTrim * leak + (near ? k.trimRate * k.yawGain * yawErr * dt : 0.0f), -0.3f, 0.3f);

    c.pitch = std::clamp(pull + m_pitchTrim - k.pitchDamping * w.x, -1.0f, 1.0f);
    c.pitch = std::min(c.pitch, (k.maxAlpha - alpha) * 8.0f); // never pulls into a stall by itself
    c.roll = std::clamp(k.rollGain * bankErr - k.rollDamping * -w.z, -1.0f, 1.0f);
    // Rudder: coordinate (cancel sideslip); point the nose with it only for the last few degrees.
    const float fine = 1.0f - smooth01(0.03f, 0.12f, off);
    c.yaw = std::clamp(k.slipGain * slip + fine * k.yawGain * yawErr + m_yawTrim + k.yawDamping * w.y, -1.0f, 1.0f);

    lastBankError = bankErr;
    lastPullGate = gate;
    return c;
}
