#pragma once
#include "voxel/world/Noise.h"
#include <atomic>
#include <cstdint>
#include <glm/glm.hpp>
#include <cmath>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

namespace voxel {

// Settings for generating a map's heights from noise. Saved in the .terrain file, so a map can
// be regenerated or extended later. `detailHeight` is never baked: it adds fine bumps between
// heightmap samples when voxels are built, so slopes aren't glassy smooth at 10 cm.
struct TerrainNoiseParams {
    uint32_t seed = 53;
    float baseHeight = 4.0f;
    float warp = 60.0f;              // domain warp distance (m); bends features so they look natural
    float continentalScale = 900.0f; // wavelength of broad lowlands/highlands (m)
    float continentalHeight = 14.0f;
    float hillScale = 200.0f;
    float hillHeight = 14.0f;
    float bumpScale = 45.0f;
    float bumpHeight = 2.5f;
    float mountainScale = 420.0f;
    float mountainHeight = 90.0f;
    float mountainStart = 0.1f;      // continental level where mountains begin ...
    float mountainFull = 0.6f;       // ... and reach full height
    float flatRadius = 0.0f;         // flat at height 0 within this distance of the map center (m)
    float flatBlend = 40.0f;
    float detailScale = 6.0f;
    float detailHeight = 0.3f;
};

// What the top of the ground is made of. Auto picks from height and slope (grass, stone on
// cliffs, snow up high, sand in basins); the others are painted by hand. Runway (asphalt) and
// RunwayMark (its white paint) are laid by TerrainMap::buildRunway and get no detail bumps.
enum class TerrainPaint : uint8_t { Auto = 0, Grass, Dirt, Stone, Sand, Snow, Runway, RunwayMark, Count };
const char* terrainPaintName(TerrainPaint p);

// A finite terrain map: a heightmap (one sample every `cellSize` meters) plus a paint layer.
// The map is centered on the world origin. This is the authored data a game ships in .terrain
// files; Terrain turns it into voxels and meshes around the camera.
//
// Heights are stored as 16-bit values in steps of 1/32 m (range about -1024..+1024 m), so a
// sample costs 3 bytes with its paint: an 8 x 8 km map at 1 m is about 200 MB in memory.
// Use 0.4-0.5 m cells for small detailed maps and 1-2 m for big ones; the detail noise fills in
// between samples either way.
//
// Thread safety: background tile generation reads the map while the editor may change it.
// Readers take `readLock()`, edits take the lock exclusively inside the edit functions.
class TerrainMap {
public:
    TerrainMap(glm::vec2 sizeMeters, float cellSize = 0.4f);

    // --- Size and lookups ----------------------------------------------------
    glm::vec2 size() const { return glm::vec2(m_samples - 1) * m_cell; }
    glm::vec2 minCorner() const { return -size() * 0.5f; }
    glm::vec2 maxCorner() const { return size() * 0.5f; }
    glm::ivec2 samples() const { return m_samples; }
    float cellSize() const { return m_cell; }
    bool contains(float x, float z) const;

    // Ground height at a world position: heightmap (bilinear) + fine detail noise.
    // Outside the map it continues the edge value. Caller holds readLock() if edits may run.
    float height(float x, float z) const;
    float baseHeight(float x, float z) const; // without the detail noise
    TerrainPaint paint(float x, float z) const;

    std::shared_lock<std::shared_mutex> readLock() const { return std::shared_lock(m_mutex); }

    // Ray against the heightfield (not voxels). Returns the hit position.
    std::optional<glm::vec3> raycast(glm::vec3 origin, glm::vec3 dir, float maxDistance) const;

    // --- Generation and editing ------------------------------------------------
    const TerrainNoiseParams& noise() const { return m_noise; }
    // Replaces every height with noise (hand edits are lost); clears paint. Uses all CPU cores.
    // Big maps take seconds: run it on a worker thread and read `progress` (0..1) for a bar.
    void generate(const TerrainNoiseParams& params, std::atomic<float>* progress = nullptr);

    static constexpr float kHeightStep = 1.0f / 32.0f;
    static constexpr float kMinHeight = -32768.0f * kHeightStep;
    static constexpr float kMaxHeight = 32767.0f * kHeightStep;
    static constexpr int kMaxSamples = 16385; // per side
    // Memory a map of this size takes, in bytes.
    static size_t memoryFor(glm::vec2 sizeMeters, float cellSize);

    enum class Brush { Raise, Lower, Smooth, Flatten, Paint };
    struct BrushStroke {
        Brush brush = Brush::Raise;
        glm::vec2 center{0.0f};   // world x, z
        float radius = 4.0f;      // m
        float strength = 2.0f;    // m/s for raise/lower; 0..1 per step for smooth/flatten
        float targetHeight = 0.0f; // flatten
        TerrainPaint paint = TerrainPaint::Grass;
    };
    // Applies one step of a brush (call every frame while the mouse is held, with that frame's dt).
    void applyBrush(const BrushStroke& stroke, float dt);

    // Flattens and paints an axis-aligned runway: from `start` (world x, z) `length` meters along
    // +X or +Z (alongX) or the negative axis (length < 0), `width` wide, level at `height`. The
    // ground blends back to the old heights over `shoulder` meters around it.
    struct Runway { glm::vec2 start{0.0f}; float length = 800.0f, width = 24.0f, height = 0.0f; bool alongX = true; };
    void buildRunway(const Runway& r, float shoulder = 40.0f);
    // A spot for a runway of this length near `around` (world x, z): the axis-aligned strip whose
    // centerline is flattest, starting `minDistance` away. Height is the strip's mean ground height.
    Runway findRunwaySite(glm::vec2 around, float length, float width, float minDistance) const;

    // Areas changed since the last call, in world x/z (min, max). Consumed by Terrain.
    struct Rect { glm::vec2 min, max; };
    std::vector<Rect> takeDirty();
    uint64_t revision() const { return m_revision; }

    // --- Files ---------------------------------------------------------------------
    // Heights are delta-coded, so a smooth 8 x 8 km map at 1 m is roughly 70-100 MB on disk.
    // load() also reads version 1 files (float heights). Safe to call from a worker thread.
    bool save(const std::string& path) const;
    static std::optional<TerrainMap> load(const std::string& path, std::atomic<float>* progress = nullptr);

    TerrainMap(TerrainMap&& o) noexcept;
    TerrainMap& operator=(TerrainMap&& o) noexcept;

private:
    float noiseHeight(const Noise2D& n, glm::vec2 p) const;
    float sample(int i, int k) const { return decode(m_heights[size_t(k) * size_t(m_samples.x) + size_t(i)]); }
    static float decode(uint16_t q) { return (float(q) - 32768.0f) * kHeightStep; }
    static uint16_t encode(float h) { return uint16_t(glm::clamp(std::round(h / kHeightStep) + 32768.0f, 0.0f, 65535.0f)); }
    // Rounds up or down at random in proportion, so brush steps smaller than kHeightStep
    // still add up over many frames.
    static uint16_t encodeDithered(float h, uint32_t hash);
    void markDirty(glm::vec2 min, glm::vec2 max);

    glm::ivec2 m_samples;
    float m_cell;
    std::vector<uint16_t> m_heights;
    std::vector<uint8_t> m_paint;
    TerrainNoiseParams m_noise;
    Noise2D m_detail;
    std::vector<Rect> m_dirty;
    uint64_t m_revision = 0;
    mutable std::shared_mutex m_mutex;
};

} // namespace voxel
