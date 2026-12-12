#pragma once
#include "voxel/world/Noise.h"
#include "voxel/world/TerrainMap.h"
#include "voxel/world/TerrainStyle.h"
#include <atomic>
#include <memory>
#include <optional>
#include <string>

namespace game {

// The game's terrain: natural ground generated from noise (lowlands, hills, ridged mountains),
// painted grass / rock / snow / sand by height and slope, plus hand-painted areas and runways.
// The engine only stores, streams, collides and draws it (voxel::TerrainMap / voxel::Terrain).

// What the map's paint layer means in this game. Auto picks from height and slope (grass, stone on
// cliffs, snow up high, sand in basins); the others are painted by hand. Runway (asphalt) and
// RunwayMark (its white paint) are laid by buildRunway and get no detail bumps.
enum class TerrainPaint : uint8_t { Auto = 0, Grass, Dirt, Stone, Sand, Snow, Runway, RunwayMark, Count };
const char* terrainPaintName(TerrainPaint p);

// Settings for generating a map's heights from noise. Saved in the .terrain file (its user data),
// so a map can be regenerated later. `detailHeight` is never baked: it adds fine bumps between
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
    // World layout (see WorldLayout). Saved after the fields above, so maps saved before these
    // existed read them as these defaults.
    float landLift = 8.0f;           // added to the land outside the flat center, so most of it is above the sea
    float seaLevel = 0.0f;           // 0 keeps the sea surface flat across every far voxel size
    float oceanWidth = 1800.0f;      // sea along the map border, from the edge (m; at most 12% of the map); 0 = none
    float coastNoise = 700.0f;       // how far the coastline wanders in and out (m)
    float seaDepth = 40.0f;          // sea floor below sea level, away from the shore (m)
    float lakeCount = 6.0f;          // lake basins dug inland (more form where the land closes in)
    float lakeRadius = 520.0f;
    float lakeDepth = 18.0f;
    float riverArea = 3.0f;          // land drained (km^2) before a stream shows as a river; 0 = no rivers
    float riverWidth = 14.0f;        // m where a river starts; wider downstream
};

// How the natural terrain looks: palette, column materials and the fine detail noise.
class NaturalTerrainStyle : public voxel::TerrainStyle {
public:
    explicit NaturalTerrainStyle(const TerrainNoiseParams& params);

    // Palette indices.
    enum : uint8_t { Grass = 1, Dirt, Stone, Sand, Snow, Bedrock, GrassDark, Asphalt, Marking, Water, Mud,
                     DeepFloor, FarWaterShallow, FarWaterMid, FarWaterDeep, CalmWater };

    voxel::Palette palette() const override;
    void fillColumn(const voxel::TerrainColumn& column, uint8_t* out, int depth) const override;
    uint8_t bedrock() const override { return Bedrock; }
    uint8_t fill() const override { return Stone; }
    uint8_t water() const override { return Water; }
    // Sea water gets full waves; lakes and rivers (surface above sea level) CalmWater, small ripples.
    uint8_t water(const voxel::TerrainColumn& c) const override;
    uint8_t farWater(const voxel::TerrainColumn& c) const override;
    float detail(float x, float z, uint8_t paint) const override;

private:
    uint8_t surfaceKind(const voxel::TerrainColumn& c) const;
    float m_detailScale, m_detailHeight, m_seaLevel;
    voxel::Noise2D m_detail, m_variation;
};

// Fills the map with noise heights (all cores; run it on a worker thread for big maps), stores
// the settings in the map's user data and gives it the natural style.
void generateNaturalTerrain(voxel::TerrainMap& map, const TerrainNoiseParams& params, std::atomic<float>* progress = nullptr);
// generateNaturalTerrain on a new map of this size, through a cache: the first time, the map is
// saved in cacheDir (as a .terrain file named after the settings); after that it's loaded from
// there in a fraction of the time, once a quick check against the generator shows it's still what
// the generator makes. Empty cacheDir: no cache. fromCache says which happened.
std::optional<voxel::TerrainMap> loadOrGenerateNaturalTerrain(glm::vec2 size, float cell, const TerrainNoiseParams& params,
                                                              const std::string& cacheDir,
                                                              std::atomic<float>* progress = nullptr,
                                                              bool* fromCache = nullptr);
// After loading a .terrain file: reads the settings back from its user data (defaults if it has
// none) and gives the map the natural style. Returns the settings.
TerrainNoiseParams applyNaturalStyle(voxel::TerrainMap& map);

// --- Runways -----------------------------------------------------------------------------
// An axis-aligned runway: from `start` (world x, z) `length` meters along +X or +Z (alongX) or the
// negative axis (length < 0), `width` wide, level at `height`.
struct Runway {
    glm::vec2 start{0.0f};
    float length = 800.0f, width = 24.0f, height = 0.0f;
    bool alongX = true;
};
// Flattens and paints the runway (asphalt, edge lines, dashed centerline, threshold bars); the
// ground blends back to the old heights over `shoulder` meters around it.
void buildRunway(voxel::TerrainMap& map, const Runway& r, float shoulder = 40.0f);
// A spot for a runway of this length near `around` (world x, z): the axis-aligned strip whose
// centerline is flattest, starting `minDistance` away. Height is the strip's mean ground height.
// Skips strips with water on them.
Runway findRunwaySite(const voxel::TerrainMap& map, glm::vec2 around, float length, float width, float minDistance);

} // namespace game
