#pragma once
#include <cstdint>

namespace voxel {

// What a voxel is made of. Stored per palette entry, so every voxel with the same color index
// shares a material. Drives mass, blast resistance and how the surface is shaded.
enum class Material : uint8_t {
    Generic = 0,
    Concrete,
    Brick,
    Wood,
    Metal,
    Glass,
    Foliage,
    Dirt,
    Light, // emissive
    Stone,
    Bedrock, // never breaks (terrain floor)
    Water,   // see-through like glass, no collision, never breaks (terrain lakes, rivers, sea)
    WaterSurface, // water seen from far away: opaque and glossy, otherwise like Water
    Count
};

struct MaterialInfo {
    const char* name;
    float density;          // kg/m^3
    float hardness;         // blast strength needed to break it (0 = anything; at or above the blast strength = nothing)
    float blastRadiusScale; // brittle materials break farther out (glass)
    float roughness;        // 0 = mirror, 1 = matte
    float metallic;         // 0..1
    float emissive;         // light emitted, in multiples of the albedo
};

const MaterialInfo& materialInfo(Material m);
// Voxels of a fluid (water) are drawn, but take no part in collision or in deciding which voxels
// are still connected to the ground.
inline bool isFluid(Material m) { return m == Material::Water || m == Material::WaterSurface; }

} // namespace voxel
