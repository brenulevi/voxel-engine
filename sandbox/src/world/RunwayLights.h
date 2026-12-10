#pragma once
#include "voxel/render/LightSprites.h"
#include "voxel/render/VoxelRenderer.h"
#include "voxel/world/TerrainMap.h"
#include <functional>
#include <vector>
#include <glm/glm.hpp>

namespace game {
using namespace voxel; // engine types (VoxelObject, Scene, LightSprites...)

// Night lighting for a TerrainMap runway, laid out like a real one:
//  - white edge lights every `edgeSpacing` m on both sides, just off the pavement;
//  - a threshold bar across each end: green toward pilots landing there, red toward the runway
//    (the end of the runway is red as you roll towards it);
//  - an approach light line of white bars ahead of each threshold with a sequenced flasher
//    ("the rabbit") running toward the runway twice a second.
// Edge and threshold lights also get small point lights so the pavement near them is lit.
class RunwayLights {
public:
    using GroundHeightFn = std::function<float(float x, float z)>;

    float edgeSpacing = 30.0f;
    float approachLength = 300.0f;
    float edgeIntensity = 60.0f;     // sprite brightness at 1 m
    float thresholdIntensity = 90.0f;
    float approachIntensity = 70.0f;
    float rabbitIntensity = 3000.0f;
    bool pointLights = true;          // near-field light on the pavement
    bool approach = true;

    RunwayLights() = default;
    // groundHeight places the approach lights, which stand past the flattened runway area.
    void build(const TerrainMap::Runway& runway, const GroundHeightFn& groundHeight);
    bool empty() const { return m_static.empty(); }

    void emit(double time, std::vector<LightSprite>& sprites, std::vector<PointLight>* lights) const;

private:
    std::vector<LightSprite> m_static;       // edge, threshold, approach bars
    std::vector<PointLight> m_pointLights;
    std::vector<glm::vec3> m_rabbit[2];      // per end, from far out toward the threshold
};

} // namespace game
