#include "voxel/world/TerrainStyle.h"

namespace voxel {

Palette TerrainStyle::palette() const {
    Palette p;
    p.set(1, {120, 118, 112, 255}, Material::Stone);
    p.set(2, {42, 40, 38, 255}, Material::Bedrock);
    return p;
}

void TerrainStyle::fillColumn(const TerrainColumn&, uint8_t* out, int depth) const {
    for (int d = 0; d < depth; ++d) out[d] = 1;
}

} // namespace voxel
