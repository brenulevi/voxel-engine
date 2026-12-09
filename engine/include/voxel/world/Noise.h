#pragma once
#include <array>
#include <cstdint>
#include <glm/vec2.hpp>

namespace voxel {

// 2D gradient (Perlin) noise with a seeded permutation, plus the usual fractal sums.
// Deterministic and thread-safe once constructed.
class Noise2D {
public:
    explicit Noise2D(uint32_t seed = 0);

    float perlin(glm::vec2 p) const; // roughly -1..1

    // Fractal Brownian motion: octaves of perlin, each at `lacunarity` times the frequency and
    // `gain` times the amplitude of the last. Normalized to roughly -1..1.
    float fbm(glm::vec2 p, int octaves, float lacunarity = 2.0f, float gain = 0.5f) const;

    // Ridged multifractal: sharp crests (1 - |noise|), good for mountain ranges. Roughly 0..1.
    float ridged(glm::vec2 p, int octaves, float lacunarity = 2.0f, float gain = 0.5f) const;

private:
    std::array<uint8_t, 512> m_perm{};
};

} // namespace voxel
