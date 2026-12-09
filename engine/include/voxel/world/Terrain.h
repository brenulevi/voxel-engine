#pragma once
#include "voxel/world/Palette.h"
#include "voxel/world/TerrainMap.h"
#include "voxel/world/VoxelObject.h"
#include <chrono>
#include <cstdint>
#include <future>
#include <glm/glm.hpp>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace voxel {

class Scene;

struct TerrainSettings {
    float voxelSize = 0.1f;
    int tileVoxels = 64;          // footprint of one voxel tile, in voxels (6.4 m at 10 cm)
    float nearRadius = 40.0f;     // full-detail, destructible voxel tiles out to here (m, counting
                                  // height above the ground, so none load while flying high)
    float farRadius = 20000.0f;   // far mesh out to here (m); the default reaches across an 8 km map
    float lodDetail = 2.0f;       // far mesh: a tile splits into 4 finer ones when the camera is
                                  // closer than lodDetail x its size. Higher = more triangles.
    float skinDepth = 3.0f;       // voxels kept below the lowest surface point of a tile (m)
    float rebuildDelay = 0.35f;   // after an edit, wait this long (s) before rebuilding voxel tiles there
    int maxTilesAddedPerFrame = 2;
    int maxTilesGenerating = 4;   // background threads generating voxel tiles at once
    int maxLodGenerating = 8;     // background threads generating far mesh tiles at once
};

struct TerrainLodVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec3 color; // linear
};

// Turns a TerrainMap into voxels and meshes. Thread-safe (reads the map under its read lock).
class TerrainGenerator {
public:
    TerrainGenerator(const TerrainSettings& settings, const TerrainMap& map);

    // Voxel tile with the given tile coordinate; columns outside the map are left empty.
    VoxelObject generateTile(glm::ivec2 tile) const;
    // Far-terrain mesh vertices for one LOD tile of `size` meters with `quads` quads per side:
    // a (quads + 3)^2 grid whose outer ring is a skirt hanging below the edge, which hides the
    // cracks where tiles of different detail meet.
    std::vector<TerrainLodVertex> generateLod(glm::ivec2 coord, float size, int quads) const;
    static Palette palette();

    // Palette indices.
    enum : uint8_t { Grass = 1, Dirt, Stone, Sand, Snow, Bedrock, GrassDark };

private:
    uint8_t surfaceKind(float x, float z, float h, float slope) const;
    const TerrainSettings& m_s;
    const TerrainMap& m_map;
    Noise2D m_variation;
};

// Streams a TerrainMap around the camera.
//
// Near the camera the ground is made of voxel tiles: ordinary static VoxelObjects in the Scene,
// so they're lit, collide and blow up like anything else. Each tile only holds the voxels from a
// few meters under its lowest surface point up to its highest; below that is an unbreakable
// bedrock layer. Tiles are generated on background threads and added a couple per frame.
// When a tile streams out, its voxels are remembered if it was damaged, so craters come back.
//
// Farther out, the ground is a height mesh (LodTile) that the renderer draws with the same
// lighting. It hides itself wherever a voxel tile is loaded. The mesh is a quadtree: every tile
// has the same number of vertices, and tiles get twice as big each level away from the camera
// (51.2 m at level 0, about 3.3 km at level 6), so the whole of a big map is drawn with roughly
// a hundred tiles. Height above the ground counts as distance, so from a plane it gets coarser.
// When the camera moves, old tiles stay until all the tiles replacing them are ready.
//
// When the map is edited, the voxel tiles under the edit are removed at once (the far mesh shows
// the new shape meanwhile) and rebuilt once editing there pauses for `rebuildDelay`.
class Terrain {
public:
    Terrain(std::shared_ptr<TerrainMap> map, const TerrainSettings& settings = {});
    ~Terrain();
    Terrain(const Terrain&) = delete;
    Terrain& operator=(const Terrain&) = delete;

    // Call once per frame. Streams tiles in and out of the scene around `focus`.
    void update(Scene& scene, glm::vec3 focus);
    // Forget all loaded tiles (call after Scene::clear()). Also drops remembered damage.
    void reset();

    TerrainMap& map() { return *m_map; }
    const TerrainMap& map() const { return *m_map; }
    const TerrainSettings& settings() const { return m_settings; }
    float tileSize() const { return float(m_settings.tileVoxels) * m_settings.voxelSize; }
    bool tileLoaded(glm::ivec2 tile) const;
    std::vector<glm::ivec2> loadedTiles() const;

    // --- Far terrain mesh ----------------------------------------------------
    using LodVertex = TerrainLodVertex;
    static constexpr int kLodTilesPerSide = 8;   // a level-0 LOD tile covers 8 x 8 voxel tiles (51.2 m)
    static constexpr int kLodQuads = 64;         // quads per LOD tile side (0.8 m apart at level 0)
    static constexpr int kLodGrid = kLodQuads + 3; // vertices per side, with the skirt
    static constexpr int kMaxLodLevel = 8;
    struct LodTile {
        glm::ivec2 coord;                  // in units of this level's tile size
        int level = 0;
        uint64_t id;                       // unique per generated mesh
        std::vector<LodVertex> vertices;   // kLodGrid^2, row-major in z then x
    };
    // The tiles to draw. They never overlap.
    const std::unordered_map<uint64_t, LodTile>& lodTiles() const { return m_lod; }
    float lodTileSize(int level = 0) const { return tileSize() * kLodTilesPerSide * float(1 << level); }

    struct Stats {
        int loadedTiles = 0;
        int generatingTiles = 0;
        int editedTiles = 0;
        int lodTiles = 0;
        int lodGenerating = 0;
        float lastAddMs = 0.0f; // main-thread cost of the last tile added (scene + physics)
    };
    const Stats& stats() const { return m_stats; }

private:
    using Clock = std::chrono::steady_clock;
    static uint64_t key(glm::ivec2 t) { return (uint64_t(uint32_t(t.x)) << 32) | uint32_t(t.y); }
    static glm::ivec2 unkey(uint64_t k) { return {int32_t(uint32_t(k >> 32)), int32_t(uint32_t(k))}; }
    // LOD tiles: 4 bits of level, 30 bits per coordinate.
    static uint64_t lodKey(int level, glm::ivec2 t) {
        return (uint64_t(level) << 60) | (uint64_t(uint32_t(t.x) & 0x3FFFFFFFu) << 30) | (uint32_t(t.y) & 0x3FFFFFFFu);
    }
    static int lodLevel(uint64_t k) { return int(k >> 60); }
    static glm::ivec2 lodCoord(uint64_t k) {
        auto ext = [](uint32_t v) { return int32_t(v << 2) >> 2; };
        return {ext(uint32_t(k >> 30) & 0x3FFFFFFFu), ext(uint32_t(k) & 0x3FFFFFFFu)};
    }
    struct Box { glm::vec2 min, max; };
    Box lodBox(uint64_t k) const;
    void selectLod(int level, glm::ivec2 coord, glm::vec2 focus, float altitude, std::vector<uint64_t>& out) const;
    bool tileInMap(glm::ivec2 tile, float size) const;
    void addTile(Scene& scene, glm::ivec2 tile, VoxelObject&& object, size_t generatedSolid);
    void handleEdits(Scene& scene);
    void updateLod(glm::vec3 focus);
    void dropFinishedDiscards();

    struct Loaded {
        VoxelObject* object;
        size_t generatedSolid; // to tell whether it was damaged (SIZE_MAX: restored from damage)
    };
    struct Edited {
        glm::ivec3 dims;
        glm::vec3 position;
        std::vector<uint8_t> voxels;
    };

    std::shared_ptr<TerrainMap> m_map;
    TerrainSettings m_settings;
    TerrainGenerator m_generator;
    std::unordered_map<uint64_t, Loaded> m_loaded;
    std::unordered_map<uint64_t, std::future<VoxelObject>> m_pending;
    std::unordered_map<uint64_t, Edited> m_edits;
    std::unordered_map<uint64_t, Clock::time_point> m_stale;     // voxel tiles waiting after a map edit
    std::unordered_map<uint64_t, LodTile> m_lod;                  // shown
    std::unordered_map<uint64_t, LodTile> m_lodReady;             // generated, waiting to be shown
    std::vector<TerrainMap::Rect> m_lodEdits;                     // map edits not yet applied to far tiles
    std::unordered_map<uint64_t, std::future<std::vector<LodVertex>>> m_lodPending;
    std::unordered_set<uint64_t> m_lodDirty;                      // far tiles to regenerate
    Clock::time_point m_lastLodRegen{};
    std::vector<std::future<VoxelObject>> m_discardTiles;          // results nobody wants any more
    std::vector<std::future<std::vector<LodVertex>>> m_discardLod;
    uint64_t m_nextLodId = 1;
    Stats m_stats;
};

} // namespace voxel
