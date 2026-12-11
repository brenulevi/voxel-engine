#pragma once
#include "voxel/world/Palette.h"
#include <cstdint>

namespace voxel {

// One column of terrain voxels being built: where it is and the shape of the ground there.
struct TerrainColumn {
    float x = 0.0f, z = 0.0f; // world position of the column center
    float height = 0.0f;      // ground height (m), detail included
    float slope = 0.0f;       // rise over run, steepest of the two axes
    float water = -1e30f;     // water surface here (m); water covers the column only if above height
    uint8_t paint = 0;        // the map's paint value here (its meaning is the game's)
    int lodLevel = 0;         // 0 = near (destructible) tile, 1+ = far tile with voxels 2^level bigger
    float voxelSize = 0.1f;   // edge of one voxel in this tile (m)
    float depthBelow = 0.0f;  // the map's real ground is this far below `height`: a deep floor that
                              // was raised (TerrainSettings::maxWaterDepth)
};

// How a terrain looks: the game decides, the engine only stores, streams and draws it.
// The engine calls these from background threads, so implementations must be thread-safe
// (const, no shared mutable state). The default is plain grey ground with no detail.
class TerrainStyle {
public:
    virtual ~TerrainStyle() = default;

    // Colors and materials of the voxel values the style uses.
    virtual Palette palette() const;
    // Voxels of one column from the surface down: out[0] is the surface voxel, out[d] the voxel
    // d below it, for d < depth. Called once per column.
    virtual void fillColumn(const TerrainColumn& column, uint8_t* out, int depth) const;
    // Voxel value for water (a palette entry with Material::Water), filling columns from the ground up
    // to the map's water surface. 0 = this style draws no water.
    virtual uint8_t water() const { return 0; }
    // The water voxel for one wet column (default: water()). Lets a style pick e.g. a sea entry
    // with waves and a calm one for ponds (the palette alpha of a Water entry is its wave strength,
    // see VoxelRenderSettings::Waves).
    virtual uint8_t water(const TerrainColumn& /*column*/) const { return water(); }
    // Water as seen from far away (far tiles from TerrainSettings::opaqueWaterLevel up): an opaque
    // palette entry (e.g. Material::WaterSurface) so those tiles skip the see-through pass. Called
    // per column, so it can follow the depth. Default: the see-through water().
    virtual uint8_t farWater(const TerrainColumn& /*column*/) const { return water(); }
    // The unbreakable bottom row of near tiles.
    virtual uint8_t bedrock() const { return 2; }
    // Solid ground below a damaged near tile, when far tiles carve its damage in.
    virtual uint8_t fill() const { return 1; }
    // Fine height added between heightmap samples (m), so slopes aren't glassy smooth. Part of
    // TerrainMap::height(), so physics and voxels agree.
    virtual float detail(float /*x*/, float /*z*/, uint8_t /*paint*/) const { return 0.0f; }
};

} // namespace voxel
