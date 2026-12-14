#include "combat/BotPilot.h"
#include <algorithm>
#include <cmath>

namespace game {

namespace {
constexpr glm::vec3 kUp(0.0f, 1.0f, 0.0f);
// A direction along horizontal heading h (unit, level) pitched up by `pitch` radians.
glm::vec3 pitched(glm::vec3 h, float pitch) { return h * std::cos(pitch) + kUp * std::sin(pitch); }
glm::vec3 level(glm::vec3 d, glm::vec3 fallback) {
    d.y = 0.0f;
    const float l = glm::length(d);
    return l > 1e-3f ? d / l : fallback;
}
} // namespace

glm::vec3 overAim(glm::vec3 nose, glm::vec3 target, float gain, float maxAngle) {
    nose = glm::normalize(nose);
    target = glm::normalize(target);
    const float angle = std::acos(std::clamp(glm::dot(nose, target), -1.0f, 1.0f));
    const glm::vec3 c = glm::cross(nose, target);
    const float s = glm::length(c);
    // On it (the cross product is then rounding noise), or far off: the aim itself.
    if (s < 1e-5f || angle >= maxAngle) return target;
    return glm::angleAxis(std::min(angle * gain, maxAngle), c / s) * nose;
}

float BotBrain::random() {
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return float(m_rng & 0xFFFFFF) / float(0xFFFFFF);
}

const char* BotBrain::modeName(BotOrders::Mode m) {
    switch (m) {
    case BotOrders::Mode::Patrol: return "patrol";
    case BotOrders::Mode::Attack: return "attack";
    case BotOrders::Mode::Defend: return "defend";
    case BotOrders::Mode::Extend: return "extend";
    case BotOrders::Mode::Energy: return "energy";
    case BotOrders::Mode::Recover: return "recover";
    }
    return "?";
}

BotOrders BotBrain::think(const BotSelf& self, const BotContact* target, const BotContact* threat, const GunSpec& gun,
                          const GroundFn& ground, float dt) {
    m_time += dt;
    const Settings& k = settings;
    const float skill = std::clamp(k.skill, 0.0f, 1.0f);
    BotOrders o;
    const glm::vec3 nose = self.rotation * glm::vec3(0, 0, -1);
    const float speed = glm::length(self.velocity);
    const glm::vec3 fwd = speed > 5.0f ? self.velocity / speed : nose;
    const glm::vec3 fwdH = level(fwd, level(nose, glm::vec3(0, 0, -1)));
    const glm::vec3 right = glm::normalize(glm::cross(fwdH, kUp));

    // --- Recover: the ground ahead along the flight path, or simply too low and sinking.
    bool danger = self.heightAboveGround < k.floorHeight * 0.4f;
    if (ground && speed > 10.0f)
        for (float t : {0.75f, 1.5f, 2.5f, 3.5f, 5.0f}) {
            const glm::vec3 p = self.position + self.velocity * t;
            if (p.y < ground(p.x, p.z) + 40.0f + 12.0f * t) danger = true;
        }
    if (self.heightAboveGround < k.floorHeight && self.velocity.y < -0.25f * speed) danger = true;
    if (danger) m_recoverUntil = m_time + 1.5f;
    if (m_time < m_recoverUntil) {
        o.mode = BotOrders::Mode::Recover;
        o.aim = pitched(fwdH, 0.45f);
        o.throttle = 1.0f;
        return o;
    }

    // --- Energy: too slow to turn or climb; unload and pick up speed.
    if (speed < 36.0f) {
        o.mode = BotOrders::Mode::Energy;
        o.aim = pitched(fwdH, self.heightAboveGround > k.floorHeight * 1.5f ? -0.15f : 0.0f);
        o.throttle = 1.0f;
        return o;
    }

    // --- Extend: about to fly into the target.
    if (target) {
        const glm::vec3 toT = target->position - self.position;
        const float range = glm::length(toT);
        const float closing = -glm::dot(target->velocity - self.velocity, toT / std::max(range, 1.0f));
        // (Head on, two airplanes close at 150 m/s: break off a good second and a half before.)
        if (closing > 5.0f && range < std::max(110.0f, closing * 1.6f)) m_extendUntil = m_time + 2.0f + random();
        if (m_time < m_extendUntil) {
            o.mode = BotOrders::Mode::Extend;
            const glm::vec3 away = level(-toT, fwdH);
            o.aim = glm::normalize(pitched(glm::normalize(fwdH + away * 0.6f), 0.2f));
            o.throttle = 1.0f;
            return o;
        }
    }

    // --- Defend: an attacker behind, in range, pointing at us (noticed after a reaction time).
    bool threatened = false;
    float breakSide = 1.0f;
    if (threat) {
        const glm::vec3 rel = self.position - threat->position;
        const float d = glm::length(rel);
        const glm::vec3 threatNose = threat->rotation * glm::vec3(0, 0, -1);
        const bool pointing = d > 1.0f && glm::dot(threatNose, rel / d) > std::cos(glm::radians(15.0f));
        const bool behind = d > 1.0f && glm::dot(fwd, -rel / d) < -std::cos(glm::radians(70.0f));
        threatened = d < 900.0f && pointing && behind;
        breakSide = glm::dot(-rel, right) >= 0.0f ? 1.0f : -1.0f; // turn into the attacker: it overshoots
    }
    m_threatSeen = threatened ? m_threatSeen + dt : 0.0f;
    if (m_threatSeen > 0.3f + (1.0f - skill) * 1.2f) m_defendUntil = m_time + 2.0f + 1.5f * random();
    if (m_time < m_defendUntil) {
        o.mode = BotOrders::Mode::Defend;
        if (m_time > m_jinkAt) {
            m_jink = (random() < 0.5f ? -1.0f : 1.0f) * (0.15f + 0.3f * random());
            m_jinkAt = m_time + 0.9f + 1.2f * random();
        }
        float v = m_jink;
        if (self.heightAboveGround < k.floorHeight * 2.0f) v = std::abs(v); // no jinking down near the ground
        o.aim = glm::normalize(fwdH * 0.35f + right * breakSide + kUp * v);
        o.throttle = 1.0f;
        return o;
    }

    // --- Attack: lead pursuit on the gun solution.
    if (target) {
        o.mode = BotOrders::Mode::Attack;
        const glm::vec3 toT = target->position - self.position;
        const float range = glm::length(toT);
        ballistics::LeadSolution lead;
        if (range < 2000.0f) {
            ballistics::LeadInput in;
            in.origin = self.position;
            in.shooterVelocity = self.velocity;
            in.targetPos = target->position;
            in.targetVel = target->velocity;
            in.targetAccel = k.useAcceleration ? target->acceleration : glm::vec3(0.0f);
            in.maxTime = 3.0f;
            lead = ballistics::solveLead(gun.round, in);
        }
        glm::vec3 aim = lead.valid ? lead.direction : glm::normalize(toT + target->velocity * (range / 800.0f));
        // Aim error: a slowly wandering offset, larger for poor pilots.
        if (m_time > m_noiseAt) {
            const float a = random() * 6.2831853f, r = std::sqrt(random());
            m_noiseTarget = glm::vec2(std::cos(a), std::sin(a)) * r * (0.002f + (1.0f - skill) * 0.02f);
            m_noiseAt = m_time + 0.4f + 0.6f * random();
        }
        m_noise += (m_noiseTarget - m_noise) * std::min(1.0f, dt * 3.0f);
        {
            const glm::vec3 s = glm::normalize(glm::cross(aim, std::abs(aim.y) < 0.95f ? kUp : glm::vec3(1, 0, 0)));
            const glm::vec3 u = glm::cross(s, aim);
            aim = glm::normalize(aim + s * m_noise.x + u * m_noise.y);
        }
        // Near the ground it won't dive steeply after a target.
        if (self.heightAboveGround < k.floorHeight * 2.0f) aim.y = std::max(aim.y, -0.2f), aim = glm::normalize(aim);
        // (MouseAimPilot follows a moving aim by itself: the solution is the aim, no over-aiming.)
        o.aim = aim;

        // Throttle: close in, but don't overshoot when already closing fast.
        const float closing = -glm::dot(target->velocity - self.velocity, toT / std::max(range, 1.0f));
        o.throttle = 1.0f;
        if (range < 500.0f && closing > 10.0f)
            o.throttle = std::clamp(1.0f - (closing - 10.0f) / 25.0f * (1.0f - range / 500.0f) * 2.0f, 0.15f, 1.0f);

        // Fire in bursts with the nose on the solution, inside gun range.
        const bool inRange = lead.valid && range < k.gunRange * (0.6f + 0.4f * skill);
        const float noseErr = std::acos(std::clamp(glm::dot(nose, lead.direction), -1.0f, 1.0f));
        const float tol = std::atan((2.5f + 5.0f * (1.0f - skill)) / std::max(range, 1.0f));
        if (!inRange || noseErr > 4.0f * tol) {
            m_burstUntil = std::min(m_burstUntil, m_time);
        } else if (m_time < m_burstUntil) {
            o.trigger = true; // hold the burst through small wobbles
        } else if (noseErr < tol && m_time > m_pauseUntil) {
            m_burstUntil = m_time + 0.5f + 0.9f * random();
            m_pauseUntil = m_burstUntil + 0.25f + 0.6f * random();
            o.trigger = true;
        }
        return o;
    }

    // --- Patrol: a gentle orbit at the patrol height.
    o.mode = BotOrders::Mode::Patrol;
    const float pitch = std::clamp((k.patrolHeight - self.heightAboveGround) * 0.003f, -0.12f, 0.2f);
    // (A small offset: mouse aim leans a few degrees for it, a turn of about 4 deg/s. A big one would
    // be a maximum-rate turn forever.)
    const float turn = 0.1f * m_patrolSign;
    const glm::vec3 h = fwdH * std::cos(turn) + right * std::sin(turn);
    o.aim = pitched(h, pitch);
    o.throttle = 0.75f;
    return o;
}

} // namespace game
