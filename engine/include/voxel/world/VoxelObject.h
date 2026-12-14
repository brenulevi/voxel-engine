#pragma once
#include "voxel/world/Palette.h"
#include "voxel/world/VoxelConnectivity.h"
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace voxel {

class GpuVolume;
struct PreparedVolume;

struct VoxelHit {
    glm::ivec3 voxel;      // grid coordinate of the voxel that was hit
    glm::ivec3 normal;     // face normal in grid space (which side was entered)
    float distance;        // world-space distance along the ray
    glm::vec3 worldPos;    // world-space hit point
    uint8_t value;         // palette index of the hit voxel
};

// A rigid "thing" made of voxels: a building, a crate, a car body.
// Dense grid of palette indices (0 = empty) with its own transform, like Teardown.
//
// Internally the grid is divided into 16^3 chunks. Chunks are only bookkeeping: they let edits
// re-upload, re-collide and re-flood-fill just the parts that changed. The object itself is
// still one free rigid body at any position and rotation.
//
// Local space: voxel (x, y, z) occupies [x, x+1] x [y, y+1] x [z, z+1] in grid units.
// `position` is where the grid's center sits in the world, +Y is up.
class VoxelObject {
public:
    explicit VoxelObject(glm::ivec3 dims, float voxelSize = 0.1f);
    ~VoxelObject();
    VoxelObject(VoxelObject&&) noexcept;
    VoxelObject& operator=(VoxelObject&&) noexcept;
    VoxelObject(const VoxelObject&) = delete;
    VoxelObject& operator=(const VoxelObject&) = delete;

    std::string name;
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};

    // Transform at the previous fixed step, for interpolated rendering. Managed by Scene.
    glm::vec3 prevPosition{0.0f};
    glm::quat prevRotation{1.0f, 0.0f, 0.0f, 0.0f};
    // Physics body, managed by Scene. kInvalidBody (0xFFFFFFFF) when it has none.
    uint32_t physicsBody = 0xFFFFFFFFu;
    bool dynamic = false;   // moves (a dynamic or kinematic body)
    bool kinematic = false; // moved by the game (Scene::moveKinematic), not by forces
    // Render hint: shade with the local surface direction instead of cube faces (terrain).
    bool smoothNormals = false;
    // Render hint for terrain tiles (see Terrain): Near tiles dither out at the edge of the near
    // area, Far (LOD) tiles hide where near tiles are fully shown.
    enum class TerrainRole : uint8_t { None, Near, Far };
    TerrainRole terrainRole = TerrainRole::None;
    // Render hint: false when no voxel uses a see-through (glass, water) palette entry even though
    // the palette has one, so the glass passes skip the object (terrain tiles without water).
    bool mayHaveGlass = true;
    // Render hint: no see-through voxel at or above this grid row (-1 = unknown). The see-through
    // pass starts its rays there (terrain water: the highest water surface in the tile).
    int glassTop = -1;

    // --- Grid access -----------------------------------------------------
    glm::ivec3 dims() const { return m_dims; }
    float voxelSize() const { return m_voxelSize; }
    bool inBounds(glm::ivec3 p) const;
    uint8_t get(glm::ivec3 p) const;                 // 0 when out of bounds
    Material materialAt(glm::ivec3 p) const { return m_palette.materials[get(p)]; }
    void set(glm::ivec3 p, uint8_t value);           // ignored when out of bounds
    void fillBox(glm::ivec3 min, glm::ivec3 max, uint8_t value); // max is exclusive
    const std::vector<uint8_t>& data() const { return m_voxels; }
    // Replaces every voxel at once (size must be dims.x * dims.y * dims.z, x fastest, then y, then z).
    void setData(std::vector<uint8_t> voxels);
    size_t solidCount() const { return m_solidCount; }

    // --- Palette ---------------------------------------------------------
    const Palette& palette() const { return m_palette; }
    void setPalette(const Palette& p);

    // --- Transforms ------------------------------------------------------
    glm::mat4 localToWorld() const;   // grid units -> world
    static glm::mat4 makeLocalToWorld(glm::vec3 position, glm::quat rotation, float voxelSize, glm::ivec3 dims);
    glm::mat4 worldToLocal() const;
    glm::mat4 interpolatedLocalToWorld(float alpha) const; // between prev and current transform
    glm::vec3 worldSize() const { return glm::vec3(m_dims) * m_voxelSize; }

    // --- Queries and edits ----------------------------------------------
    std::optional<VoxelHit> raycast(glm::vec3 origin, glm::vec3 dir, float maxDistance) const;
    // Blast damage: a voxel at distance d breaks if strength * (1 - d / (radius * blastRadiusScale))
    // reaches its material's hardness. Returns voxels removed.
    // removed: if given, receives the grid cell and palette index of every voxel taken out.
    struct RemovedVoxel { glm::ivec3 cell; uint8_t palette; };
    int carveSphere(glm::vec3 worldCenter, float radius, float strength = 1.0f, std::vector<RemovedVoxel>* removed = nullptr);

    // --- Chunks ------------------------------------------------------------
    static constexpr int kChunkSize = 16;
    glm::ivec3 chunkDims() const { return m_chunkDims; }
    int chunkCount() const { return m_chunkDims.x * m_chunkDims.y * m_chunkDims.z; }
    int chunkIndex(glm::ivec3 c) const { return c.x + m_chunkDims.x * (c.y + m_chunkDims.y * c.z); }
    glm::ivec3 chunkCoord(int index) const;
    glm::ivec3 chunkMin(int index) const { return chunkCoord(index) * kChunkSize; }
    glm::ivec3 chunkMax(int index) const { return glm::min(chunkMin(index) + kChunkSize, m_dims); } // exclusive

    // --- Change tracking -------------------------------------------------
    // Render side: chunks whose voxels must be re-uploaded (consumed by VoxelRenderer).
    bool voxelsDirty() const { return !m_renderDirty.empty(); }
    const std::vector<int>& renderDirtyChunks() const { return m_renderDirty; }
    bool paletteDirty() const { return m_paletteDirty; }
    void clearDirty(); // render-side flags
    // Simulation side: chunks whose collision / connectivity must be rebuilt (consumed by Scene).
    bool collisionDirty() const { return !m_collisionDirty.empty(); }
    std::vector<int> takeCollisionDirtyChunks();
    // Bumped by every change to the voxels or the palette (not by moving the object).
    // Drop the GPU copy (GL thread only); the object can then be destroyed on any thread.
    void releaseGpu();
    // Has a GPU copy (VoxelRenderer uploads new volumes within a time budget; until then they aren't drawn).
    bool onGpu() const { return m_gpu != nullptr; }
    uint32_t contentVersion() const { return m_contentVersion; }

    // Per-chunk connected components, maintained by Scene for destruction.
    VoxelConnectivity connectivity;

private:
    friend class VoxelRenderer;

    size_t index(glm::ivec3 p) const { return size_t(p.x) + size_t(m_dims.x) * (size_t(p.y) + size_t(m_dims.y) * size_t(p.z)); }
    void markDirty(glm::ivec3 min, glm::ivec3 max);
    void markAllDirty();

    glm::ivec3 m_dims;
    float m_voxelSize;
    std::vector<uint8_t> m_voxels;
    size_t m_solidCount = 0;
    Palette m_palette;

    glm::ivec3 m_chunkDims;
    std::vector<int> m_renderDirty;
    std::vector<int> m_collisionDirty;
    std::vector<uint8_t> m_chunkFlags; // bit 0: in m_renderDirty, bit 1: in m_collisionDirty
    bool m_paletteDirty = true;

    std::unique_ptr<GpuVolume> m_gpu; // created lazily by VoxelRenderer
    // Render data built ahead of time on any thread (VoxelRenderer::prepare), used by the first upload
    // if the content hasn't changed since.
    std::unique_ptr<PreparedVolume> m_prepared;
    uint32_t m_contentVersion = 0;
};

} // namespace voxel
