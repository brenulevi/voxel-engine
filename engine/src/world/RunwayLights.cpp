#include "voxel/world/RunwayLights.h"
#include <cmath>

namespace voxel {

void RunwayLights::build(const TerrainMap::Runway& r, const GroundHeightFn& groundHeight) {
    m_static.clear();
    m_pointLights.clear();
    m_rabbit[0].clear();
    m_rabbit[1].clear();

    // Runway space: u along the strip from r.start, v across it (same as TerrainMap::buildRunway).
    const glm::vec2 dir = r.alongX ? glm::vec2(r.length < 0 ? -1.0f : 1.0f, 0.0f) : glm::vec2(0.0f, r.length < 0 ? -1.0f : 1.0f);
    const glm::vec2 side(-dir.y, dir.x);
    const float len = std::abs(r.length), hw = r.width * 0.5f;
    const float lampHeight = 0.35f;
    auto at = [&](float u, float v, float h) {
        const glm::vec2 p = r.start + dir * u + side * v;
        return glm::vec3(p.x, h + lampHeight, p.y);
    };
    const glm::vec3 dir3(dir.x, 0.0f, dir.y);
    const glm::vec3 warmWhite(1.0f, 0.82f, 0.55f), green(0.1f, 1.0f, 0.3f), red(1.0f, 0.05f, 0.03f);

    auto sprite = [&](glm::vec3 p, glm::vec3 color, float intensity, glm::vec3 direction, float coneCos) {
        LightSprite s;
        s.position = p;
        s.color = color;
        s.intensity = intensity;
        s.size = 0.25f;
        s.direction = direction;
        s.coneCos = coneCos;
        m_static.push_back(s);
    };
    auto point = [&](glm::vec3 p, glm::vec3 color, float intensity, float range) {
        PointLight l;
        l.position = p;
        l.color = color;
        l.intensity = intensity;
        l.range = range;
        l.castShadows = false;
        m_pointLights.push_back(l);
    };

    // Edge lights.
    const int edgeCount = std::max(int(std::floor(len / edgeSpacing)), 1);
    for (int i = 0; i <= edgeCount; ++i) {
        const float u = len * float(i) / float(edgeCount);
        for (float s : {-1.0f, 1.0f}) {
            const glm::vec3 p = at(u, s * (hw + 1.0f), r.height);
            sprite(p, warmWhite, edgeIntensity, {}, 0.0f);
            point(p, warmWhite, 3.0f, 8.0f);
        }
    }

    // Threshold bars, each lamp green outward (toward the approach) and red inward.
    for (int end = 0; end < 2; ++end) {
        const float u = end == 0 ? -1.0f : len + 1.0f;
        const glm::vec3 outward = end == 0 ? -dir3 : dir3;
        for (float v = -hw; v <= hw + 0.01f; v += 3.0f) {
            const glm::vec3 p = at(u, v, r.height);
            sprite(p, green, thresholdIntensity, outward, 0.1f);
            sprite(p, red, thresholdIntensity * 0.7f, -outward, 0.1f);
            if (std::abs(v) > hw - 4.0f || std::fmod(std::abs(v) + 0.01f, 9.0f) < 1.0f) point(p, green, 2.0f, 6.0f);
        }
    }

    // Approach lights: a white bar every 30 m out to approachLength, each bar 5 lamps 1 m apart.
    if (approach) {
        for (int end = 0; end < 2; ++end) {
            const glm::vec3 outward = end == 0 ? -dir3 : dir3;
            for (float k = approachLength; k >= 30.0f - 0.01f; k -= 30.0f) {
                const float u = end == 0 ? -k : len + k;
                const glm::vec2 c2 = r.start + dir * u;
                const float h = groundHeight ? std::max(groundHeight(c2.x, c2.y), r.height - 30.0f) : r.height;
                for (int j = -2; j <= 2; ++j) sprite(at(u, float(j), h), warmWhite, approachIntensity, outward, 0.0f);
                m_rabbit[end].push_back(at(u, 0.0f, h) + glm::vec3(0.0f, 0.4f, 0.0f));
            }
        }
    }
}

void RunwayLights::emit(double time, std::vector<LightSprite>& sprites, std::vector<PointLight>* lights) const {
    sprites.insert(sprites.end(), m_static.begin(), m_static.end());
    if (lights && pointLights) lights->insert(lights->end(), m_pointLights.begin(), m_pointLights.end());
    // The rabbit: one flash runs down each approach line toward the runway every 0.5 s.
    for (int end = 0; end < 2; ++end) {
        const auto& line = m_rabbit[end];
        if (line.empty()) continue;
        const float cycle = 0.5f;
        const float t = float(std::fmod(time, double(cycle))) / cycle;
        const int lit = int(t * float(line.size() + 2)); // two dark steps at the end of each run
        if (lit >= int(line.size())) continue;
        LightSprite s;
        s.position = line[size_t(lit)];
        s.color = glm::vec3(0.9f, 0.95f, 1.0f);
        s.intensity = rabbitIntensity;
        s.size = 0.3f;
        sprites.push_back(s);
    }
}

} // namespace voxel
