#include "combat/Guns.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace game {

void Guns::reload(const GunSpec& spec, size_t gunCount) {
    m_ammo.assign(gunCount, spec.ammoPerGun);
    m_rounds.assign(gunCount, 0);
    m_ammoMax = spec.ammoPerGun * int(gunCount);
    // The guns cycle out of step with each other, so a burst is a steady stream.
    const float interval = 60.0f / std::max(spec.roundsPerMinute, 1.0f);
    m_cooldown.resize(gunCount);
    for (size_t i = 0; i < gunCount; ++i) m_cooldown[i] = interval * float(i) / float(std::max<size_t>(gunCount, 1));
    m_fired = 0;
    m_flash = 0.0f;
}

int Guns::ammo() const { return std::accumulate(m_ammo.begin(), m_ammo.end(), 0); }

glm::vec3 Guns::boreDirection(const GunSpec& spec, glm::vec3 mount) {
    const glm::vec3 converge(0.0f, 0.0f, -std::max(spec.convergence, 10.0f));
    return glm::normalize(converge - mount);
}

float Guns::random() {
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return float(m_rng & 0xFFFFFF) / float(0xFFFFFF);
}

float Guns::gaussian() {
    const float u = std::max(random(), 1e-6f), v = random();
    return std::sqrt(-2.0f * std::log(u)) * std::cos(6.2831853f * v);
}

void Guns::update(const GunSpec& spec, const std::vector<glm::vec3>& mounts, glm::vec3 position, glm::quat rotation,
                  glm::vec3 velocity, glm::vec3 angularVelocity, float dt, std::vector<Bullet>& out,
                  const voxel::VoxelObject* shooter, int shooterId, bool cosmetic) {
    if (m_ammo.size() != mounts.size()) reload(spec, mounts.size());
    m_muzzles.resize(mounts.size());
    for (size_t i = 0; i < mounts.size(); ++i) m_muzzles[i] = position + rotation * mounts[i];
    m_flash = std::max(0.0f, m_flash - dt);
    const float interval = 60.0f / std::max(spec.roundsPerMinute, 1.0f);
    for (size_t i = 0; i < mounts.size(); ++i) {
        float& cd = m_cooldown[i];
        cd -= dt;
        if (!trigger || (m_ammo[i] <= 0 && !infiniteAmmo)) {
            cd = std::max(cd, 0.0f); // the bolt waits, ready to fire as soon as the trigger is pressed
            continue;
        }
        const glm::vec3 r = rotation * mounts[i];
        const glm::vec3 muzzleVel = velocity + glm::cross(angularVelocity, r);
        const glm::vec3 bore = rotation * boreDirection(spec, mounts[i]);
        // Two axes across the bore for the dispersion.
        const glm::vec3 side = glm::normalize(glm::cross(bore, std::abs(bore.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
        const glm::vec3 up = glm::cross(side, bore);
        while (cd <= 0.0f && (m_ammo[i] > 0 || infiniteAmmo)) {
            const float late = -cd; // how long ago in this step the round left
            Bullet b;
            const glm::vec3 dir = glm::normalize(bore + side * (gaussian() * spec.dispersion) + up * (gaussian() * spec.dispersion));
            b.velocity = muzzleVel + dir * spec.round.muzzleVelocity;
            // From where the muzzle was when it fired (the airplane has moved on since).
            b.position = m_muzzles[i] - velocity * late;
            b.prevPosition = b.position;
            b.stepTime = late;
            b.shooter = shooter;
            b.shooterId = shooterId;
            b.cosmetic = cosmetic;
            b.tracer = spec.tracerEvery > 0 && m_rounds[i]++ % spec.tracerEvery == 0;
            out.push_back(b);
            if (!infiniteAmmo) --m_ammo[i];
            ++m_fired;
            m_flash = 0.05f;
            cd += interval;
        }
    }
}

} // namespace game
