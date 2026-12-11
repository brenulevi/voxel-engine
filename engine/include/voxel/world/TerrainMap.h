#pragma once
#include "voxel/world/TerrainStyle.h"
#include <algorithm>
#include <functional>
#include <memory>
#include <atomic>
#include <cstdint>
#include <glm/glm.hpp>
#include <cmath>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

namespace voxel {

// A finite terrain map: a heightmap (one sample every `cellSize` meters) plus a paint layer (one
// byte per sample; what the values mean is up to the game, e.g. grass / rock / runway, with 0
// usually "pick from height and slope"). How it looks comes from its TerrainStyle (the game's).
// The map is centered on the world origin. This is the authored data a game ships in .terrain
// files; Terrain turns it into voxels and meshes around the camera.
//
// Water (lakes, rivers, sea) is a second, coarser layer: the height of the water surface, one sample
// every kWaterStep height cells, or none. Where the surface is above the ground, Terrain fills the
// columns with water voxels up to it (the style says which voxel). The surface may slope (rivers);
// what is water and what is land is decided by the fine heightmap against it, so shores are as
// detailed as the ground. How the water is laid out is up to the game (generateWater).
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

    // Ground height at a world position: heightmap (bilinear) + the style's fine detail.
    // Outside the map it continues the edge value. Caller holds readLock() if edits may run.
    float height(float x, float z) const;
    float baseHeight(float x, float z) const; // without the detail
    uint8_t paint(float x, float z) const;
    // Water surface height at a world position, or kNoWater where the map has none. Outside the map
    // it continues the edge, like the heights. Where it is below height(), there is no water.
    float waterLevel(float x, float z) const;
    // Depth of water over the ground here (0 = dry).
    float waterDepth(float x, float z) const { return std::max(waterLevel(x, z) - height(x, z), 0.0f); }
    bool hasWater() const { return m_waterAny; }

    // The game's look for this map (palette, column materials, fine detail). Set it before the map
    // is streamed (Terrain reads it from worker threads); null = the plain default style.
    void setStyle(std::shared_ptr<const TerrainStyle> style) { m_style = std::move(style); }
    const TerrainStyle& style() const;

    std::shared_lock<std::shared_mutex> readLock() const { return std::shared_lock(m_mutex); }

    // Ray against the heightfield (not voxels). Returns the hit position.
    std::optional<glm::vec3> raycast(glm::vec3 origin, glm::vec3 dir, float maxDistance) const;

    // --- Generation and editing ------------------------------------------------
    // Replaces every height with heightAt(world x, z) (hand edits are lost) and clears paint. Rows run
    // on all CPU cores, so heightAt must be thread-safe. Big maps take seconds: run it on a worker
    // thread and read `progress` (0..1) for a bar.
    void generate(const std::function<float(glm::vec2)>& heightAt, std::atomic<float>* progress = nullptr);
    // Replaces the water layer: levelAt(world x, z) gives the water surface there, or kNoWater for
    // none. Sampled every kWaterStep cells (all cores, so it must be thread-safe). Clear with nullptr.
    void generateWater(const std::function<float(glm::vec2)>& levelAt);
    glm::ivec2 waterSamples() const { return m_waterSamples; }
    float waterCellSize() const { return m_cell * float(kWaterStep); }

    // Game data saved with the map (e.g. the generator settings it was made with), up to 4 KB.
    const std::vector<uint8_t>& userData() const { return m_userData; }
    void setUserData(std::vector<uint8_t> data) { m_userData = std::move(data); }

    static constexpr float kHeightStep = 1.0f / 32.0f;
    static constexpr float kMinHeight = -32768.0f * kHeightStep;
    static constexpr float kMaxHeight = 32767.0f * kHeightStep;
    static constexpr int kMaxSamples = 16385; // per side
    static constexpr int kWaterStep = 4;      // height cells per water cell
    static constexpr float kNoWater = -1e30f;
    // Memory a map of this size takes, in bytes.
    static size_t memoryFor(glm::vec2 sizeMeters, float cellSize);

    enum class Brush { Raise, Lower, Smooth, Flatten, Paint };
    struct BrushStroke {
        Brush brush = Brush::Raise;
        glm::vec2 center{0.0f};   // world x, z
        float radius = 4.0f;      // m
        float strength = 2.0f;    // m/s for raise/lower; 0..1 per step for smooth/flatten
        float targetHeight = 0.0f; // flatten
        uint8_t paint = 1;        // paint brush value
    };
    // Applies one step of a brush (call every frame while the mouse is held, with that frame's dt).
    void applyBrush(const BrushStroke& stroke, float dt);

    // Edits every sample of the cells covering [min, max] (world x, z): `edit` gets the sample's
    // position and may change its height and paint. Takes the write lock and marks the area dirty.
    void editRegion(glm::vec2 min, glm::vec2 max, const std::function<void(glm::vec2 position, float& height, uint8_t& paint)>& edit);

    // Areas changed since the last call, in world x/z (min, max). Consumed by Terrain.
    struct Rect { glm::vec2 min, max; };
    std::vector<Rect> takeDirty();
    uint64_t revision() const { return m_revision; }

    // --- Files ---------------------------------------------------------------------
    // Heights are delta-coded, so a smooth 8 x 8 km map at 1 m is roughly 70-100 MB on disk.
    // load() also reads version 1 files (float heights) and version 2 files (no water). Safe to call from a worker thread.
    bool save(const std::string& path) const;
    static std::optional<TerrainMap> load(const std::string& path, std::atomic<float>* progress = nullptr);

    TerrainMap(TerrainMap&& o) noexcept;
    TerrainMap& operator=(TerrainMap&& o) noexcept;

private:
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
    std::vector<uint8_t> m_userData;
    glm::ivec2 m_waterSamples{0};
    std::vector<uint16_t> m_water; // 0 = no water, else encode(level)
    bool m_waterAny = false;
    void resetWater();
    std::shared_ptr<const TerrainStyle> m_style;
    std::vector<Rect> m_dirty;
    uint64_t m_revision = 0;
    mutable std::shared_mutex m_mutex;
};

} // namespace voxel
