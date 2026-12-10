#pragma once
#include <glm/vec3.hpp>
#include <cstdint>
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

    // Coarse occupancy for empty-space skipping in the raymarch: an R8UI 3D texture with 3 levels.
    // A texel of level l covers a (4 << l)^3 brick of voxels (4, 8, 16); bit 0 = the brick holds
    // any voxel, bit 1 = it holds an opaque (non-glass) voxel, bit 2 = it or one of its 26 neighbours
    // at the same level holds an opaque voxel (for the coarse depth pre-pass; only kept up to date
    // while that pass is on: nearOpaqueValid). Level 0 is occDims, a multiple of 4,
    // so each 16^3 chunk maps onto whole texels of every level and edits update chunk by chunk.
    static constexpr int kOccLevels = 3;
    unsigned occupancyTexture = 0;
    glm::ivec3 occDims{0};
    std::vector<uint8_t> occ[kOccLevels]; // CPU copy of each level, x fastest
    glm::ivec3 occLevelDims(int level) const { return occDims >> level; }
    bool nearOpaqueValid = false;
    size_t occupancyBytes() const { return occ[0].size() + occ[1].size() + occ[2].size(); }
    uint64_t id = 0;      // unique per volume, never reused
    uint32_t version = 0; // bumped by every voxel or palette upload (for shadow caching)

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
