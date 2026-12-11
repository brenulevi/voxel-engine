#include "voxel/world/Particles.h"
#include <algorithm>
#include <cmath>

namespace voxel {

ParticleSystem::ParticleSystem(int maxParticles) : m_max(maxParticles) { m_particles.reserve(size_t(std::min(maxParticles, 65536))); }

float ParticleSystem::random() {
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return float(m_rng & 0xFFFFFFu) / float(0xFFFFFF);
}

void ParticleSystem::emit(const VoxelParticle& p) {
    if (int(m_particles.size()) >= m_max) {
        // Full: replace a random older one, so a big burst still shows.
        if (m_particles.empty()) return;
        m_particles[size_t(random() * float(m_particles.size() - 1))] = p;
        return;
    }
    m_particles.push_back(p);
}

void ParticleSystem::emit(const ParticleBurst& b) {
    auto sym = [&] { return random() * 2.0f - 1.0f; };
    for (int i = 0; i < b.count; ++i) {
        VoxelParticle p;
        const glm::vec3 off(sym() * b.positionSpread.x, sym() * b.positionSpread.y, sym() * b.positionSpread.z);
        p.position = b.position + off;
        p.velocity = b.velocity + glm::vec3(sym() * b.velocitySpread.x, sym() * b.velocitySpread.y, sym() * b.velocitySpread.z);
        if (b.radialSpeed != 0.0f) {
            glm::vec3 d(sym(), sym(), sym());
            if (glm::dot(off, off) > 1e-6f) d += glm::normalize(off) * 1.5f;
            if (glm::dot(d, d) < 1e-6f) d = glm::vec3(0, 1, 0);
            p.velocity += glm::normalize(d) * b.radialSpeed * (0.5f + 0.5f * random());
        }
        p.color = glm::max(b.color * (1.0f + sym() * b.colorJitter), glm::vec3(0.0f));
        p.size = std::max(0.005f, b.size + sym() * b.sizeSpread);
        p.life = std::max(0.05f, b.life + sym() * b.lifeSpread);
        p.gravity = b.gravity;
        p.drag = b.drag;
        p.endSize = b.endSize;
        p.bounce = b.bounce;
        p.emissive = b.emissive;
        emit(p);
    }
}

void ParticleSystem::update(float dt) {
    if (frozen || dt <= 0.0f) return;
    const bool floor = bool(floorHeight);
    size_t n = m_particles.size();
    for (size_t i = 0; i < n;) {
        VoxelParticle& p = m_particles[i];
        p.age += dt;
        bool dead = p.age >= p.life;
        if (!dead) {
            p.velocity.y -= 9.81f * p.gravity * dt;
            if (p.drag > 0.0f) p.velocity = wind + (p.velocity - wind) * std::exp(-p.drag * dt);
            p.position += p.velocity * dt;
            if (floor) {
                const float h = floorHeight(p.position.x, p.position.z);
                const float half = p.size * 0.5f;
                if (p.position.y - half < h) {
                    if (p.bounce < 0.0f) dead = true;
                    else {
                        p.position.y = h + half;
                        if (p.velocity.y < 0.0f) p.velocity.y = -p.velocity.y * p.bounce;
                        p.velocity.x *= 0.6f;
                        p.velocity.z *= 0.6f;
                    }
                }
            }
        }
        if (dead) {
            m_particles[i] = m_particles[--n];
            continue;
        }
        ++i;
    }
    m_particles.resize(n);
}

} // namespace voxel
