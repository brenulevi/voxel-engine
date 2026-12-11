#include "world/SunFlare.h"

namespace game {

voxel::LensFlareSettings sunLensFlare() {
    using E = voxel::FlareElement;
    voxel::LensFlareSettings s;
    s.intensity = 1.0f;
    s.occlusionRadius = 0.012f;
    s.responseTime = 0.08f; // the propeller sweeping past the sun doesn't make it flicker
    s.glare = 0.07f;
    s.chromatic = 0.4f;
    // Sun: glow, six-bladed aperture starburst, a faint anamorphic streak and a rainbow halo.
    // Then the ghosts along the axis through the screen center: hexagons (the aperture) and discs,
    // cool blue-green with one warm ghost, bigger and fainter the farther out.
    s.elements = {
        {E::Glow, 0.0f, 0.20f, {1.0f, 0.95f, 0.85f}, 0.35f, 6, 0.3f},
        {E::Starburst, 0.0f, 0.28f, {1.0f, 0.96f, 0.88f}, 0.28f, 6, 0.3f},
        {E::Streak, 0.0f, 0.45f, {0.8f, 0.88f, 1.0f}, 0.10f, 6, 0.3f},
        {E::Halo, 0.0f, 0.38f, {1.0f, 1.0f, 1.0f}, 0.03f, 6, 0.1f},
        {E::Polygon, 0.22f, 0.03f, {0.9f, 1.0f, 0.75f}, 0.112f, 6, 0.25f},
        {E::Disc, 0.40f, 0.018f, {0.6f, 0.8f, 1.0f}, 0.160f, 6, 0.4f},
        {E::Polygon, 0.60f, 0.065f, {0.55f, 0.75f, 1.0f}, 0.080f, 6, 0.2f},
        {E::Ring, 0.74f, 0.10f, {0.8f, 0.65f, 1.0f}, 0.064f, 6, 0.12f},
        {E::Disc, 0.86f, 0.04f, {1.0f, 0.75f, 0.45f}, 0.112f, 6, 0.5f},
        {E::Polygon, 1.08f, 0.12f, {0.5f, 1.0f, 0.75f}, 0.056f, 6, 0.15f},
        {E::Disc, 1.32f, 0.075f, {0.7f, 0.7f, 1.0f}, 0.064f, 6, 0.6f},
    };
    return s;
}

} // namespace game
