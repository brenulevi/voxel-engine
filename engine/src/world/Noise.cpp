#include "voxel/world/Noise.h"
#include <glm/common.hpp>
#include <cmath>
#include <numeric>

namespace voxel {

Noise2D::Noise2D(uint32_t seed) {
    std::array<uint8_t, 256> p;
    std::iota(p.begin(), p.end(), uint8_t(0));
    // Fisher-Yates with a small LCG, so the same seed gives the same world on every platform.
    uint32_t s = seed * 747796405u + 2891336453u;
    for (int i = 255; i > 0; --i) {
        s = s * 1664525u + 1013904223u;
        int j = int((s >> 8) % uint32_t(i + 1));
        std::swap(p[size_t(i)], p[size_t(j)]);
    }
    for (size_t i = 0; i < 512; ++i) m_perm[i] = p[i & 255];
}

namespace {
float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
// 8 gradient directions: (1,1) (1,-1) (-1,1) (-1,-1) (1,0) (-1,0) (0,1) (0,-1). A table instead of a
// switch (no branches); the products are exact, so the result is the same as x + y, x - y, ... .
constexpr float kGradX[8] = {1, 1, -1, -1, 1, -1, 0, 0};
constexpr float kGradY[8] = {1, -1, 1, -1, 0, 0, 1, -1};
inline float grad(uint8_t h, float x, float y) { return kGradX[h & 7] * x + kGradY[h & 7] * y; }
} // namespace

float Noise2D::perlin(glm::vec2 p) const {
    const float fx = std::floor(p.x), fy = std::floor(p.y);
    const int xi = int(fx) & 255, yi = int(fy) & 255;
    const float x = p.x - fx, y = p.y - fy;
    const float u = fade(x), v = fade(y);
    const int a = m_perm[size_t(xi)] + yi, b = m_perm[size_t(xi + 1)] + yi;
    const float gaa = grad(m_perm[size_t(a)], x, y);
    const float gab = grad(m_perm[size_t(a + 1)], x, y - 1.0f);
    const float gba = grad(m_perm[size_t(b)], x - 1.0f, y);
    const float gbb = grad(m_perm[size_t(b + 1)], x - 1.0f, y - 1.0f);
    const float x1 = gaa + (gba - gaa) * u;
    const float x2 = gab + (gbb - gab) * u;
    return (x1 + (x2 - x1) * v) * 0.7071f;
}

float Noise2D::fbm(glm::vec2 p, int octaves, float lacunarity, float gain) const {
    float sum = 0.0f, amp = 1.0f, norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += perlin(p + glm::vec2(float(i) * 17.3f, float(i) * -9.1f)) * amp; // offset decorrelates octaves
        norm += amp;
        p *= lacunarity;
        amp *= gain;
    }
    return sum / norm;
}

float Noise2D::ridged(glm::vec2 p, int octaves, float lacunarity, float gain) const {
    float sum = 0.0f, amp = 1.0f, norm = 0.0f, weight = 1.0f;
    for (int i = 0; i < octaves; ++i) {
        float n = 1.0f - std::abs(perlin(p + glm::vec2(float(i) * 31.7f, float(i) * 11.9f)));
        n *= n;
        n *= weight;               // crests get detail, valleys stay smooth
        weight = glm::clamp(n * 2.0f, 0.0f, 1.0f);
        sum += n * amp;
        norm += amp;
        p *= lacunarity;
        amp *= gain;
    }
    return sum / norm;
}

} // namespace voxel
