#pragma once
#include "voxel/world/VoxelObject.h"
#include <string>
#include <vector>

namespace voxel::vox {

// Loads a MagicaVoxel .vox file. Every model in the file becomes one VoxelObject.
// Model translations from the scene graph are applied (rotations are not yet).
// MagicaVoxel is Z-up; models are converted to the engine's Y-up convention.
// MATL render types map to materials: metal -> Metal, glass/blend -> Glass, emit -> Light.
// Everything else is Generic; set more specific materials on the palette after loading.
// Returns an empty vector and logs on failure.
std::vector<VoxelObject> load(const std::string& path, float voxelSize = 0.1f);

// Writes one object as a single-model .vox file (max 256 voxels per axis).
bool save(const std::string& path, const VoxelObject& object);

} // namespace voxel::vox
