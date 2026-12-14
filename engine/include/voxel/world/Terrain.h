#pragma once
#include "voxel/physics/PhysicsWorld.h"
#include "voxel/world/Palette.h"
#include "voxel/world/TerrainMap.h"
#include "voxel/world/VoxelObject.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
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
    float farRadius = 20000.0f;   // far voxels out to here (m); the default reaches across an 8 km map
    float lodPixels = 2.0f;       // far voxels: a tile splits into 4 finer ones while its voxels would
                                  // look bigger than this many pixels on screen (see setView)
    int farTileColumns = 64;      // footprint of one far tile, in its own voxels (any level)
    float skinDepth = 3.0f;       // voxels kept below the lowest surface point of a near tile (m)
    int farSkinRows = 3;          // far tiles: voxels kept below their lowest column, enough to close
                                  // gaps against a coarser neighbour
    // Tiles are built this far (m) outside the map too, continuing its edge (heights, paint and water
    // clamp to the edge): e.g. a sea at the map's border that reaches the horizon. 0 = the map ends.
    float beyondMap = 0.0f;
    // Water deeper than this (m) gets a raised floor: only the top maxWaterDepth meters are water
    // voxels, solid ground under them (the style sees how far it was raised, TerrainColumn::depthBelow,
    // and can make that floor look deep). Keeps sea tiles about as short as land ones. 0 = no limit.
    float maxWaterDepth = 0.0f;
    // Far tiles from this LOD level up draw water with the style's opaque farWater() voxel instead of
    // see-through water, so the see-through pass skips them. 0 = all water stays see-through.
    int opaqueWaterLevel = 0;
    float fadeWidth = 8.0f;       // near tiles blend into the far voxels over this band at the edge (m)
    bool smoothShading = false;   // shade terrain with the slope instead of cube faces (not cubic)
    float rebuildDelay = 0.35f;   // after an edit, wait this long (s) before rebuilding voxel tiles there
    // Adding a finished voxel tile to the scene (body + bookkeeping) runs on the main thread: up to
    // addBudgetMs of it per frame, at least one tile (0 = maxTilesAddedPerFrame tiles instead).
    float addBudgetMs = 2.0f;
    int maxTilesAddedPerFrame = 2;
    // Do the connectivity labelling, physics shape and render data (occupancy bricks) of a voxel tile
    // on its background thread too, so adding it only adds the body. Off = all of that on the main thread.
    bool prepareInBackground = true;
    // Start generating tiles this many seconds of movement ahead (camera velocity), and keep them
    // ready until they come within nearRadius. 0 = no prefetch.
    float prefetchSeconds = 1.5f;
    int maxTilesGenerating = 4;   // background threads generating voxel tiles at once
    int maxLodGenerating = 8;     // background threads generating far tiles at once
};

// Turns a TerrainMap into voxels, with the materials its TerrainStyle picks. Thread-safe (reads the
// map under its read lock).
class TerrainGenerator {
public:
    TerrainGenerator(const TerrainSettings& settings, const TerrainMap& map);

    // Voxel tile with the given tile coordinate; columns outside the map are left empty.
    VoxelObject generateTile(glm::ivec2 tile) const;
    // Damaged near tile, to carve into far tiles so craters show from a distance.
    struct Damage {
        glm::ivec2 tile;                                  // near tile coordinate
        glm::ivec3 dims;
        glm::vec3 position;                               // object center
        std::shared_ptr<const std::vector<uint8_t>> voxels;
    };
    // Far tile at LOD `level` (1+): farTileColumns^2 columns of voxels 2^level times bigger than near
    // voxels. Heights come from the map; where `damage` overlaps, each big voxel is solid if most
    // of the small voxels inside it still are.
    VoxelObject generateLod(int level, glm::ivec2 coord, const std::vector<Damage>& damage) const;

private:
    bool inside(float x, float z) const; // within the map, or within beyondMap of it
    // Ground heights (sea floor raised to maxWaterDepth), water levels and how far each floor was
    // raised, for a W x W grid of columns at pos(i, k). Caller holds the map's read lock.
    void sampleColumns(int W, const std::function<glm::vec2(int, int)>& pos, std::vector<float>& h,
                       std::vector<float>& level, std::vector<float>& raised) const;
    const TerrainSettings& m_s;
    const TerrainMap& m_map;
};

// Streams a TerrainMap around the camera.
//
// Near the camera the ground is made of voxel tiles: ordinary static VoxelObjects in the Scene,
// so they're lit, collide and blow up like anything else. Each tile only holds the voxels from a
// few meters under its lowest surface point up to its highest; below that is an unbreakable
// bedrock layer. Tiles are generated on background threads and added a couple per frame.
// When a tile streams out, its voxels are remembered if it was damaged, so craters come back.
//
// Farther out, the ground is still voxels, just bigger ones (voxel LOD). Far tiles form a
// quadtree: every tile has the same farTileColumns^2 columns, and each level down halves the
// voxel size (20 cm at level 1, 1.6 m at level 4, 6.4 m at level 6). A tile splits while its voxels
// would look bigger than lodPixels on screen. Height above the ground counts as distance.
// Far tiles are drawn only (no physics) and aren't in the Scene; the renderer gets them from
// lodObjects(). They're built from the map plus any damaged near tiles, so craters stay visible
// with less detail. When the camera moves, old tiles stay until all their replacements are
// ready. Near tiles dither into the far tiles over `fadeWidth` at the edge of the near area.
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
    // The camera's vertical field of view (radians) and the viewport height (pixels), for picking
    // far-voxel sizes by how big they look on screen. Call before update() when either changes.
    void setView(float fovY, int viewportHeight) { m_fovY = fovY; m_viewportHeight = std::max(viewportHeight, 1); }
    // Forget all loaded tiles (call after Scene::clear()). Also drops remembered damage and craters.
    void reset();

    // A blast that every voxel tile made from now on gets, wherever it is: for blasts on ground that
    // may not be loaded here (another player's, in multiplayer; a replay). Scene::explode only
    // reaches the tiles that are loaded, so call both. Tiles being generated right now get it too.
    // (Far tiles show it once a near tile there has been loaded.)
    void addCrater(glm::vec3 center, float radius, float strength = 1.0f);
    size_t craterCount() const;

    TerrainMap& map() { return *m_map; }
    const TerrainMap& map() const { return *m_map; }
    const TerrainSettings& settings() const { return m_settings; }
    float tileSize() const { return float(m_settings.tileVoxels) * m_settings.voxelSize; }
    bool tileLoaded(glm::ivec2 tile) const;
    // The voxel tile's object (in the scene), or nullptr while it isn't loaded.
    const VoxelObject* tileObject(glm::ivec2 tile) const;

    // Cross-fade between voxel tiles and the far mesh, for the renderer: distances (from the
    // focus x/z, with height above the ground counted in) where voxels start and finish fading.
    // The band ends inside the area where tiles are always loaded.
    glm::vec2 fadeRange() const;
    glm::vec2 fadeFocus() const { return m_focus; }
    float fadeAltitude() const { return m_altitude; }
    std::vector<glm::ivec2> loadedTiles() const;

    // --- Far voxel tiles ------------------------------------------------------
    static constexpr int kMaxLodLevel = 12;
    struct LodTile {
        glm::ivec2 coord;                  // in units of this level's tile size
        int level = 0;
        std::unique_ptr<VoxelObject> object;
        int waitedFrames = 0;              // generated but not shown yet: updates spent waiting
    };
    // A generated far tile waits at most this many updates for its upload before it's shown anyway
    // (a burst bigger than the renderer's upload budget then shows a hole for a few frames instead
    // of holding the old tiles, and the detail, back until the uploads catch up).
    static constexpr int kMaxUploadWaitFrames = 3;
    // Far tiles to draw. They never overlap each other. The renderer uploads them (so the
    // pointers aren't const); don't keep them past the next update().
    const std::vector<VoxelObject*>& lodObjects() const { return m_lodObjects; }
    // Far tiles generated but not shown yet: the renderer uploads them (without drawing them), and a
    // tile replaces the ones under it only once it's on the GPU, so a swap never leaves a hole for
    // the frames its upload waits on the renderer's upload budget. Same lifetime as lodObjects().
    const std::vector<VoxelObject*>& lodStaged() const { return m_lodStaged; }
    // Far voxel size and far tile size at a level: farTileColumns voxels of voxelSize * 2^level.
    float lodVoxelSize(int level) const { return m_settings.voxelSize * float(1 << level); }
    float lodTileSize(int level) const { return float(m_settings.farTileColumns) * lodVoxelSize(level); }

    struct Stats {
        int loadedTiles = 0;
        int generatingTiles = 0;
        int editedTiles = 0;
        int lodTiles = 0;
        int lodGenerating = 0;
        int lodStaged = 0; // far tiles generated, waiting for their upload before they're shown
        int lodKept = 0;   // shown far tiles no longer wanted, kept until their replacements show
        float lastAddMs = 0.0f; // main-thread cost of the last tile added (scene + physics)
        // This frame (main thread): tiles added and removed, and what adding them cost; update() and the
        // far tile part of it.
        int tilesAdded = 0, tilesRemoved = 0, readyTiles = 0, prefetching = 0;
        float addMs = 0.0f, addConnectivityMs = 0.0f, addBodyMs = 0.0f, removeMs = 0.0f, updateMs = 0.0f, lodMs = 0.0f;
        // Background threads, last tile: generating the voxels, and the work done ahead (connectivity,
        // shape, render data).
        float workerGenMs = 0.0f, workerPrepareMs = 0.0f;
        // updateLod breakdown: quadtree walk, collecting/swapping tiles, starting jobs; GL textures
        // of tiles going away (freed here; the rest of each tile is freed on a worker).
        float lodSelectMs = 0.0f, lodSwapMs = 0.0f, lodLaunchMs = 0.0f, gpuReleaseMs = 0.0f;
        glm::vec2 velocity{0.0f}; // focus velocity used for prefetching (m/s)
    };
    const Stats& stats() const { return m_stats; }
    // Streaming options that may change at any time (for A/B profiling).
    void setStreaming(bool prepareInBackground, float addBudgetMs, float prefetchSeconds) {
        m_settings.prepareInBackground = prepareInBackground;
        m_settings.addBudgetMs = addBudgetMs;
        m_settings.prefetchSeconds = prefetchSeconds;
    }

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
    std::vector<TerrainGenerator::Damage> damageFor(uint64_t lodKey) const;
    void markLodDirty(glm::vec2 min, glm::vec2 max) { m_lodEdits.push_back({min, max}); }
    void selectLod(int level, glm::ivec2 coord, glm::vec2 focus, float altitude, std::vector<uint64_t>& out) const;
    bool tileInMap(glm::ivec2 tile, float size) const;
    // A voxel tile from a background job, with whatever was done ahead for it.
    struct TileResult {
        VoxelObject object{glm::ivec3(1)};
        VoxelShapeRef shape;    // null: built when added
        size_t generatedSolid = 0; // SIZE_MAX: restored from damage
        size_t craters = 0;        // addCrater blasts already carved into it
        float genMs = 0.0f, prepareMs = 0.0f;
    };
    struct Crater {
        glm::vec3 center;
        float radius, strength;
    };
    std::vector<Crater> m_craters;
    mutable std::mutex m_craterMutex;
    // Carves craters [first, count) that reach the object. Returns how many it checked (count).
    size_t carveCraters(VoxelObject& o, size_t first) const;
    void addTile(Scene& scene, glm::ivec2 tile, TileResult&& result);
    void prepareTile(TileResult& r, bool ahead) const;
    void handleEdits(Scene& scene);
    // Blast holes in a voxel tile below the map's water surface fill with water.
    void refillWater(VoxelObject& o);
    void updateLod(glm::vec3 focus);
    void dropFinishedDiscards();

    struct Loaded {
        VoxelObject* object;
        size_t generatedSolid; // to tell whether it was damaged (SIZE_MAX: restored from damage)
        size_t lastSolid = 0;  // solid count when far tiles last saw it
    };
    struct Edited {
        glm::ivec3 dims;
        glm::vec3 position;
        std::shared_ptr<const std::vector<uint8_t>> voxels;
    };

    std::shared_ptr<TerrainMap> m_map;
    TerrainSettings m_settings;
    TerrainGenerator m_generator;
    std::unordered_map<uint64_t, Loaded> m_loaded;
    std::unordered_map<uint64_t, std::future<TileResult>> m_pending;
    std::unordered_map<uint64_t, TileResult> m_ready;            // finished ahead of need (prefetch)
    std::unordered_map<uint64_t, Edited> m_edits;
    std::unordered_map<uint64_t, Clock::time_point> m_stale;     // voxel tiles waiting after a map edit
    std::unordered_map<uint64_t, LodTile> m_lod;                  // shown
    std::unordered_map<uint64_t, LodTile> m_lodReady;             // generated, waiting to be shown
    std::unordered_map<uint64_t, LodTile> m_lodReplace;           // regenerated shown tiles, waiting for upload
    std::vector<TerrainMap::Rect> m_lodEdits;                     // map edits not yet applied to far tiles
    std::unordered_map<uint64_t, std::future<VoxelObject>> m_lodPending;
    std::unordered_set<uint64_t> m_lodDirty;                      // far tiles to regenerate
    Clock::time_point m_lastLodRegen{};
    std::vector<std::future<TileResult>> m_discardTiles;          // results nobody wants any more
    std::vector<std::future<VoxelObject>> m_discardLod;
    std::vector<std::future<void>> m_discardObjects;              // tiles being freed on a worker
    // Free a tile that left the scene or the far set: GL textures now, memory and physics shape on a worker.
    void discardLater(std::unique_ptr<VoxelObject> object, std::shared_ptr<void> physicsShape = {});
    std::vector<VoxelObject*> m_lodObjects;
    std::vector<VoxelObject*> m_lodStaged;
    Stats m_stats;
    glm::vec2 m_focus{0.0f};
    float m_altitude = 0.0f;
    glm::vec2 m_velocity{0.0f};     // smoothed focus velocity (m/s), for prefetching
    glm::vec2 m_prevFocus{0.0f};
    Clock::time_point m_prevTime{};
    bool m_haveFocus = false;
    float m_fovY = 1.2217305f; // 70 degrees
    int m_viewportHeight = 900;
};

} // namespace voxel
