#pragma once
#include <glm/vec3.hpp>
#include <vector>

namespace voxel {

// GPU copy of one VoxelObject: an R8UI 3D texture of palette indices, a 256x1 sRGB
// palette color texture and a 256x1 material texture (roughness, metallic, emissive, glass). Owned by the VoxelObject, managed by VoxelRenderer.
class GpuVolume {
public:
    explicit GpuVolume(glm::ivec3 dims);
    ~GpuVolume();
    GpuVolume(const GpuVolume&) = delete;
    GpuVolume& operator=(const GpuVolume&) = delete;

    unsigned voxelTexture = 0;
    unsigned paletteTexture = 0;
    unsigned materialTexture = 0;
    glm::ivec3 dims;

    // Light emitted by Light-material voxels, one cluster per chunk (count 0 = none).
    // Kept in grid space so it moves and breaks with the object.
    struct EmissiveCluster {
        glm::vec3 center{0.0f}; // grid units
        glm::vec3 color{0.0f};  // average linear albedo
        float count = 0.0f;     // number of light voxels
        float extent = 0.0f;    // grid units from center to the farthest light voxel
    };
    std::vector<EmissiveCluster> emissive;
    int emissiveCount = 0; // chunks with count > 0
};

} // namespace voxel
