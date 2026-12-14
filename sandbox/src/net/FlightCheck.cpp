#include "net/FlightCheck.h"
#include "combat/Ballistics.h"
#include "vehicles/Airplane.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <glm/gtc/quaternion.hpp>

namespace game {

namespace {
constexpr float kG = 9.81f;
std::string format(const char* f, float a, float b) {
    char s[160];
    std::snprintf(s, sizeof(s), f, a, b);
    return s;
}
} // namespace

FlightLimits FlightLimits::forAirplane(const AirplaneSpec& spec) {
    FlightLimits l;
    // (A shot-up airplane is lighter: bound it as if it had lost a fifth of its mass, about what it
    // can lose before it is out of the fight.)
    const float mass = std::max(spec.mass * 0.8f, 1.0f);
    l.powerPerMass = spec.enginePower * spec.propEfficiency / mass; // the power that reaches the air
    l.thrustAccel = spec.staticThrust / mass;
    float area = 0.0f, side = 0.0f;
    for (const AeroSurface& s : spec.surfaces) {
        area += s.area;
        if (std::abs(s.normal.x) > 0.7f) side += s.area; // a fin: it lifts sideways
    }
    // Lift: every surface at a generous maximum lift coefficient (flaps out); drag: the body broadside.
    const float bodyDrag = spec.bodyDragArea.x + spec.bodyDragArea.y + spec.bodyDragArea.z;
    l.aeroPerQ = (area * 1.6f + bodyDrag) / mass;
    l.sideAeroPerQ = (side * 1.6f + spec.bodyDragArea.x) / mass;
    // The least drag: zero-lift drag of every surface and the body nose on (no induced drag), on the
    // full mass (a heavier airplane slows less: the generous side).
    float cd0 = spec.bodyDragArea.z;
    for (const AeroSurface& s : spec.surfaces) cd0 += s.area * s.zeroLiftDrag;
    l.minDragPerQ = cd0 / std::max(spec.mass, 1.0f);
    return l;
}

void FlightCheck::violation(double t, float weight, const std::string& why) {
    m_suspicion += weight;
    ++m_violations;
    m_why = why;
    if (m_suspicion >= limits.suspicionLimit) m_distrustUntil = t + limits.distrustTime;
}

void FlightCheck::state(double t, const voxel::net::NetTransform& s) {
    if (!m_samples.empty() && t <= m_samples.back().t) return;
    const FlightLimits& k = limits;
    m_suspicion = std::max(0.0f, m_suspicion - k.suspicionFade * float(t - m_suspicionTime));
    m_suspicionTime = t;
    const float speed = glm::length(s.velocity), spin = glm::length(s.angularVelocity);
    if (speed > k.maxSpeed) violation(t, 1.0f, format("flew %.0f m/s (at most %.0f)", speed, k.maxSpeed));
    if (spin > k.maxSpin) violation(t, 1.0f, format("spun %.1f rad/s (at most %.1f)", spin, k.maxSpin));
    if (groundHeight) {
        const float g = groundHeight(s.position.x, s.position.z);
        if (s.position.y < g - k.belowGround) violation(t, 0.3f, format("flew %.0f m under the ground%s", g - s.position.y, 0.0f));
    }

    if (!m_samples.empty()) {
        const Sample& p = m_samples.back();
        const float dt = float(t - p.t);
        if (dt > 1.0f) {
            // A gap in its states: it can't have gone further than its speed, nor gained more energy
            // than its engine gives in that time.
            const float reach = (std::max(glm::length(p.s.velocity), speed) + 30.0f) * dt;
            const float gain = kG * (s.position.y - p.s.position.y) + 0.5f * (speed * speed - glm::dot(p.s.velocity, p.s.velocity));
            if (glm::distance(s.position, p.s.position) > reach || gain > k.powerPerMass * dt + k.energySlack)
                violation(t, 3.0f, format("jumped %.0f m in %.1f s", glm::distance(s.position, p.s.position), dt));
            m_samples.clear();
        } else {
            // Moved as its velocity says (trapezoid: exact for a steady acceleration).
            const glm::vec3 predicted = p.s.position + (p.s.velocity + s.velocity) * (0.5f * dt);
            const float off = glm::distance(predicted, s.position);
            if (off > k.positionSlack) // (weighed by how far: a teleport is no measuring error)
                violation(t, std::clamp(off / (2.0f * k.positionSlack), 1.0f, 4.0f), format("moved %.1f m off its velocity in %.2f s", off, dt));
            // Turned as its spin says (world angular velocity).
            const glm::vec3 w = (p.s.angularVelocity + s.angularVelocity) * 0.5f;
            const float wl = glm::length(w);
            const glm::quat turned = wl > 1e-5f ? glm::angleAxis(wl * dt, w / wl) * p.s.rotation : p.s.rotation;
            const float rot = 2.0f * std::acos(std::clamp(std::abs(glm::dot(glm::normalize(turned), glm::normalize(s.rotation))), 0.0f, 1.0f));
            if (rot > k.rotationSlack) violation(t, 1.0f, format("turned %.2f rad off its spin in %.2f s", rot, dt));
        }
    }
    m_samples.push_back({t, s});
    while (m_samples.size() > 2 && m_samples.front().t < t - 5.5) m_samples.pop_front();

    // Over windows (single states are too noisy): the latest sample at least `span` old.
    auto olderThan = [&](double span) -> const Sample* {
        const Sample* found = nullptr;
        for (const Sample& x : m_samples)
            if (t - x.t >= span) found = &x;
        return found;
    };
    // Forces: what pushed it beyond gravity, against what its wings and body can push at the fastest
    // it flew in the window (and where the air is thinnest... densest: the most lift), plus thrust.
    // The reported point isn't its center of mass, so its spin adds a little (w^2 r, alpha r).
    if (const Sample* o = olderThan(0.25); o && t >= m_nextForceCheck) {
        const float span = float(t - o->t);
        const glm::vec3 a = (s.velocity - o->s.velocity) / span + glm::vec3(0.0f, kG, 0.0f);
        float q = 0.0f, w = 0.0f;
        for (const Sample& x : m_samples)
            if (x.t >= o->t) {
                q = std::max(q, 0.5f * ballistics::airDensity(x.s.position.y) * glm::dot(x.s.velocity, x.s.velocity));
                w = std::max(w, glm::length(x.s.angularVelocity));
            }
        const float alpha = glm::length(s.angularVelocity - o->s.angularVelocity) / span;
        const float spinPart = k.comOffset * (w * w + alpha);
        const float can = k.aeroPerQ * q + k.thrustAccel + k.accelSlack + spinPart;
        // Sideways (along its wings, halfway through the window): only the fin and the body's side
        // push that way, so turning without banking is out.
        const glm::vec3 wings = glm::normalize(glm::slerp(o->s.rotation, s.rotation, 0.5f) * glm::vec3(1, 0, 0));
        const float sideways = std::abs(glm::dot(a, wings));
        const float canSide = k.sideAeroPerQ * q + k.accelSlack + spinPart;
        if (glm::length(a) > can) {
            violation(t, 1.0f, format("pushed %.0f m/s^2 where it can %.0f", glm::length(a), can));
            m_nextForceCheck = t + 0.5; // (one event, one violation: a crash, a collision)
        } else if (sideways > canSide) {
            violation(t, 1.0f, format("pushed %.0f m/s^2 sideways where it can %.0f", sideways, canSide));
            m_nextForceCheck = t + 0.5;
        }
    }
    // Energy: height and speed together grow no faster than its engine gives, less drag. Two ways:
    //  - over a second: a sudden gain is an impossible move;
    //  - an account kept all along: what the engine can give less the least drag, minus what it
    //    gained. Energy it couldn't have had (a speed hack, a sneaked climb, a boost) puts it in
    //    debt, and it stays untrusted until drag has taken that energy off again (it has slowed or
    //    come down to what it could really have). The credit it can bank is small, so the
    //    generosity of the bounds can't be saved up for later.
    if (m_samples.size() >= 2) {
        const Sample& p = m_samples[m_samples.size() - 2];
        const float dt = float(t - p.t);
        auto energy = [](const voxel::net::NetTransform& x) { return kG * x.position.y + 0.5f * glm::dot(x.velocity, x.velocity); };
        auto dragPower = [&](const voxel::net::NetTransform& x) {
            const float v = glm::length(x.velocity);
            return k.minDragPerQ * 0.5f * ballistics::airDensity(x.position.y) * v * v * v;
        };
        const float drag = dt <= 1.0f ? 0.5f * (dragPower(p.s) + dragPower(s)) : 0.0f; // (over a gap: the engine only)
        m_account = std::min(m_account + (k.powerPerMass - drag) * dt - (energy(s) - energy(p.s)), k.energyCredit);
        m_lowestAccount = std::min(m_lowestAccount, m_account);
        // (The reported point isn't its center of mass: its spin puts up to |v| |w| r in the speed.)
        const bool debt = m_account + k.comOffset * speed * spin + k.energyDebtSlack < 0.0f;
        if (debt) {
            if (!m_inDebt) {
                ++m_violations;
                m_why = format("has %.0f J/kg more energy than it could have%s", -m_account, 0.0f);
            }
            m_distrustUntil = std::max(m_distrustUntil, t + 1.0); // (as long as it lasts, and a moment)
        }
        m_inDebt = debt;
    }
    for (const double window : {1.0}) {
    double& next = m_nextEnergyCheck;
    if (const Sample* o = olderThan(window); o && t >= next) {
        const float span = float(t - o->t);
        const float gain = kG * (s.position.y - o->s.position.y) + 0.5f * (speed * speed - glm::dot(o->s.velocity, o->s.velocity));
        const float spinSlack = k.comOffset * (speed * spin + glm::length(o->s.velocity) * glm::length(o->s.angularVelocity));
        // ... less what drag takes at the least (power = drag * speed; averaged over the window).
        float dragPower = 0.0f;
        int n = 0;
        for (const Sample& x : m_samples)
            if (x.t >= o->t) {
                const float v = glm::length(x.s.velocity);
                dragPower += k.minDragPerQ * 0.5f * ballistics::airDensity(x.s.position.y) * v * v * v;
                ++n;
            }
        dragPower /= float(std::max(n, 1));
        const float slack = k.energySlack;
        const float can = (k.powerPerMass - dragPower) * span + slack + spinSlack;
        m_worstEnergy = std::max(m_worstEnergy, gain - (can - slack)); // (diagnostics: the slack honest flights use)
        if (gain > can) {
            // (How far over counts: a big jump is no measuring error.)
            const float weight = std::clamp(1.5f * (gain - can) / std::max(k.energySlack, 1.0f), 1.5f, 4.0f);
            violation(t, weight, format("gained %.0f J/kg of energy where its engine gives %.0f", gain, can));
            next = t + window;
        }
    }
    }
}

} // namespace game
