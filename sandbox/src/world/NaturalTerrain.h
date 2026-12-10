#pragma once
#include "voxel/world/Noise.h"
#include "voxel/world/TerrainMap.h"
#include "voxel/world/TerrainStyle.h"
#include <atomic>
#include <memory>
#include <optional>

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
};

// How the natural terrain looks: palette, column materials and the fine detail noise.
class NaturalTerrainStyle : public voxel::TerrainStyle {
public:
    explicit NaturalTerrainStyle(const TerrainNoiseParams& params);

    // Palette indices.
    enum : uint8_t { Grass = 1, Dirt, Stone, Sand, Snow, Bedrock, GrassDark, Asphalt, Marking };

    voxel::Palette palette() const override;
    void fillColumn(const voxel::TerrainColumn& column, uint8_t* out, int depth) const override;
    uint8_t bedrock() const override { return Bedrock; }
    uint8_t fill() const override { return Stone; }
    float detail(float x, float z, uint8_t paint) const override;

private:
    uint8_t surfaceKind(const voxel::TerrainColumn& c) const;
    float m_detailScale, m_detailHeight;
    voxel::Noise2D m_detail, m_variation;
};

// Fills the map with noise heights (all cores; run it on a worker thread for big maps), stores
// the settings in the map's user data and gives it the natural style.
void generateNaturalTerrain(voxel::TerrainMap& map, const TerrainNoiseParams& params, std::atomic<float>* progress = nullptr);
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
Runway findRunwaySite(const voxel::TerrainMap& map, glm::vec2 around, float length, float width, float minDistance);

} // namespace game
