#include "voxel/world/Material.h"
#include <cstddef>

namespace voxel {

namespace {
// Densities are rough real-world values. Hardness is tuned for gameplay: a strength-1 blast
// clears wood almost to its full radius, concrete to half, and barely dents metal.
constexpr MaterialInfo kMaterials[] = {
    //  name        density  hard  radius rough metal emit
    {"generic",     1500.0f, 0.40f, 1.0f, 0.80f, 0.0f, 0.0f},
    {"concrete",    2300.0f, 0.50f, 1.0f, 0.95f, 0.0f, 0.0f},
    {"brick",       1900.0f, 0.40f, 1.0f, 0.90f, 0.0f, 0.0f},
    {"wood",         600.0f, 0.15f, 1.0f, 0.75f, 0.0f, 0.0f},
    {"metal",       7800.0f, 0.85f, 1.0f, 0.35f, 1.0f, 0.0f},
    {"glass",       2500.0f, 0.02f, 2.0f, 0.05f, 0.0f, 0.0f},
    {"foliage",      300.0f, 0.00f, 1.3f, 1.00f, 0.0f, 0.0f},
    {"dirt",        1600.0f, 0.20f, 1.0f, 1.00f, 0.0f, 0.0f},
    {"light",       1200.0f, 0.10f, 1.5f, 0.50f, 0.0f, 4.0f},
    {"stone",       2600.0f, 0.60f, 1.0f, 0.90f, 0.0f, 0.0f},
    {"bedrock",     3000.0f, 1e6f,  1.0f, 0.95f, 0.0f, 0.0f},
    {"water",       1000.0f, 1e6f,  1.0f, 0.02f, 0.0f, 0.0f},
    {"water (far)", 1000.0f, 1e6f,  1.0f, 0.12f, 0.0f, 0.0f},
};
static_assert(sizeof(kMaterials) / sizeof(kMaterials[0]) == std::size_t(Material::Count));
} // namespace

const MaterialInfo& materialInfo(Material m) {
    auto i = std::size_t(m);
    return kMaterials[i < std::size_t(Material::Count) ? i : 0];
}

} // namespace voxel
