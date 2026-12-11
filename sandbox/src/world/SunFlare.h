#pragma once
#include <voxel/render/LensFlare.h>

namespace game {

// The sandbox's sun lens flare: what a camera lens behind the airplane would show. The engine's
// LensFlareRenderer draws it; this picks the elements and how strong it is.
voxel::LensFlareSettings sunLensFlare();

} // namespace game
