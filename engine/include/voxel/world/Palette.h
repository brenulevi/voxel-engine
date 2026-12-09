#pragma once
#include "voxel/world/Material.h"
#include <array>
#include <cstdint>
#include <glm/vec4.hpp>

namespace voxel {

// 256 entries, indexed by the voxel value. Index 0 means "empty" and is never drawn.
// Each entry has a color and a material.
struct Palette {
    std::array<glm::u8vec4, 256> colors{};
    std::array<Material, 256> materials{}; // Generic by default

    void set(uint8_t index, glm::u8vec4 color, Material material) {
        colors[index] = color;
        materials[index] = material;
    }

    static Palette defaultPalette(); // simple hue/brightness ramp, used when a file has none
};

} // namespace voxel
