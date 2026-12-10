#pragma once
#include "voxel/render/LightSprites.h"
#include "voxel/render/VoxelRenderer.h"
#include <vector>
#include <glm/glm.hpp>

namespace voxel { class VoxelObject; }

namespace game {
using namespace voxel; // engine types (VoxelObject, Scene, LightSprites...)


// An aircraft's exterior lights: red (left) and green (right) wingtip navigation lights, a white
// tail light, and white anti-collision strobes on the wingtips (a double flash every 1.2 s).
// Their places are found from the voxels (the wingtips are the outermost voxels along x, the tail
// the rearmost along z; the airplane looks down -Z), so any airplane model gets them.
struct NavLights {
    // Local grid coordinates of each light (see VoxelObject's local space).
    glm::vec3 leftTip{0.0f}, rightTip{0.0f}, tail{0.0f};
    bool valid = false;

    bool navigation = true;
    bool strobes = true;
    float navIntensity = 40.0f;     // sprite brightness at 1 m
    float strobeIntensity = 2000.0f;
    float strobePeriod = 1.2f;      // s

    static NavLights fromObject(const VoxelObject& object);

    // Adds this frame's sprites (seen from afar) and point lights (what they light up close).
    // time: seconds, drives the strobes. alpha: render interpolation, as for VoxelRenderer::render.
    void emit(const VoxelObject& object, float alpha, double time, std::vector<LightSprite>& sprites,
              std::vector<PointLight>& lights) const;
};

} // namespace game
