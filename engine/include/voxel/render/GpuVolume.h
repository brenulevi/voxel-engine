#pragma once
#include <glm/vec3.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace voxel {

// GPU copy of one VoxelObject: an R8UI 3D texture of palette indices, a 256x1 sRGB
// palette color texture and a 256x1 material texture (roughness, metallic, emissive, glass). Owned by the VoxelObject, managed by VoxelRenderer.
class GpuVolume {
public:
    explicit GpuVolume(glm::ivec3 dims);
    static glm::ivec3 occDimsFor(glm::ivec3 dims) { return (dims + 15) / 16 * 4; }
    ~GpuVolume();
    GpuVolume(const GpuVolume&) = delete;
    GpuVolume& operator=(const GpuVolume&) = delete;

    // Deleting a volume's textures right away stalls the driver for a frame or so while frames
    // still in flight use them (12-19 ms per near tile on a GTX 1660). retire() queues the volume
    // instead; collectRetired() (once a frame, GL thread) deletes those queued at least kRetireFrames
    // frames ago, within budgetMs (at least one), or all of them with all = true.
    static constexpr uint32_t kRetireFrames = 4;
    static void retire(std::unique_ptr<GpuVolume> volume);
    static int collectRetired(float budgetMs, bool all = false);
    static size_t retiredCount();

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

// The CPU side of a GpuVolume's first upload (occupancy levels and emissive clusters), built on
// any thread by VoxelRenderer::prepare so the upload itself only copies data to the GPU.
struct PreparedVolume {
    uint32_t contentVersion = 0; // VoxelObject::contentVersion() it was built from
    glm::ivec3 occDims{0};
    std::vector<uint8_t> occ[GpuVolume::kOccLevels];
    std::vector<GpuVolume::EmissiveCluster> emissive;
    int emissiveCount = 0;
};

} // namespace voxel
