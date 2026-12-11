#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <vector>
#include <glm/glm.hpp>

namespace voxel {

// One voxel particle: a small axis-aligned cube (spray, splash drops, debris, smoke puffs). Drawn
// lit and shadowed like the voxel world (VoxelRenderer::setParticles), not as soft sprites.
struct VoxelParticle {
    glm::vec3 position{0.0f};
    float size = 0.1f;          // cube edge (m) at birth
    glm::vec3 velocity{0.0f};
    float age = 0.0f;           // s
    glm::vec3 color{1.0f};      // linear
    float life = 1.0f;          // s until it's gone
    float gravity = 1.0f;       // times 9.81 m/s^2 down (negative rises: smoke)
    float drag = 0.0f;          // 1/s, velocity relative to the air decays by exp(-drag * dt)
    float endSize = 0.0f;       // fraction of size at the end of its life (cubes shrink away)
    float bounce = -1.0f;       // on reaching the floor: < 0 dies, else keeps this fraction of speed
    float emissive = 0.0f;      // glow (sparks, embers), times the color
};

// What to throw out in one burst. Each particle gets the base values plus a random part.
struct ParticleBurst {
    int count = 10;
    glm::vec3 position{0.0f};
    glm::vec3 positionSpread{0.0f};   // half extent of a box around position
    glm::vec3 velocity{0.0f};
    glm::vec3 velocitySpread{1.0f};   // half extent, per axis
    float radialSpeed = 0.0f;         // plus this much outward from position (m/s, randomized 50-100%)
    glm::vec3 color{1.0f};
    float colorJitter = 0.05f;        // brightness variation, +-
    float size = 0.1f, sizeSpread = 0.0f;
    float life = 1.0f, lifeSpread = 0.0f;
    float gravity = 1.0f;
    float drag = 0.0f;
    float endSize = 0.0f;
    float bounce = -1.0f;
    float emissive = 0.0f;
};

// Simulates voxel particles on the CPU (ballistic with drag, wind, an optional floor). Owned by
// the game; the VoxelRenderer draws whatever it holds.
class ParticleSystem {
public:
    explicit ParticleSystem(int maxParticles = 40000);

    void emit(const VoxelParticle& p);
    void emit(const ParticleBurst& burst);
    void update(float dt);
    void clear() { m_particles.clear(); }

    std::span<const VoxelParticle> particles() const { return m_particles; }
    int count() const { return int(m_particles.size()); }
    int maxParticles() const { return m_max; }
    void setMaxParticles(int n) { m_max = n; }

    // Optional floor at world (x, z): ground or water surface. Particles below it die (or bounce).
    std::function<float(float x, float z)> floorHeight;
    glm::vec3 wind{0.0f}; // m/s; drag pulls particles toward it
    bool frozen = false;  // paused (still drawn)

private:
    float random(); // 0..1
    std::vector<VoxelParticle> m_particles;
    int m_max;
    uint32_t m_rng = 0x2545F491u;
};

} // namespace voxel
