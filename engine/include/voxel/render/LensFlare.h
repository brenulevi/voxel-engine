#pragma once
#include "voxel/render/Shader.h"
#include <chrono>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace voxel {

class Camera;
struct VoxelRenderSettings;

// One element of a lens flare. Ghosts sit on the line from the sun through the screen center:
// position 0 is on the sun, 0.5 the center, 1 the sun's mirror point (past 1 or below 0 is fine).
struct FlareElement {
    enum Shape : int {
        Glow = 0,      // soft round glow (the bright bloom around the sun)
        Disc = 1,      // a ghost: flat disc with a slightly brighter rim
        Ring = 2,      // thin ring
        Polygon = 3,   // the aperture's shape: `sides` blades, soft edge
        Starburst = 4, // thin rays out of the sun (diffraction spikes)
        Streak = 5,    // anamorphic streak: a long, thin horizontal line through the sun
        Halo = 6,      // big faint rainbow ring around the sun
    };
    Shape shape = Disc;
    float position = 0.5f;       // along the sun -> center -> mirror axis
    float size = 0.05f;          // radius as a fraction of the screen height
    glm::vec3 color{1.0f};       // tint (multiplied by the sun's hue)
    float intensity = 0.1f;      // added brightness at the element's center (display units, 1 = white)
    int sides = 6;               // Polygon blades, Starburst rays
    float softness = 0.3f;       // edge width as a fraction of the radius
};

struct LensFlareSettings {
    bool enabled = true;
    float intensity = 1.0f;          // multiplies everything
    // Visibility: the depth buffer is sampled over a disc this big around the sun (fraction of the
    // screen height): a sun half hidden behind a hill gives half a flare. Clouds in front dim it
    // through the cloud renderer's transmittance.
    float occlusionRadius = 0.012f;
    float responseTime = 0.08f;      // s, smooths visibility (a propeller blade doesn't make it flicker)
    // The flare fades as the sun nears the screen edge: from fully on until edgeFade of the way to the edge, gone a bit past it (1.15).
    float edgeFade = 0.85f;
    // Veiling glare: the whole image washes out a little when you look into the sun.
    float glare = 0.06f;
    float glareFalloff = 2.5f;       // how quickly it fades as the sun moves away from the center
    // Ghost colors get a fringe: red outside, blue inside, this much (0 = none).
    float chromatic = 0.35f;
    std::vector<FlareElement> elements = defaultElements();

    // A plain camera-lens look; games set their own.
    static std::vector<FlareElement> defaultElements();
};

// Draws a sun lens flare over the finished frame (after clouds; additive, display space).
// Sun visibility is measured on the GPU from the scene depth and the clouds, then smoothed
// over time, so there is no readback and no stall.
class LensFlareRenderer {
public:
    explicit LensFlareRenderer(const std::string& shaderDir);
    ~LensFlareRenderer();
    LensFlareRenderer(const LensFlareRenderer&) = delete;
    LensFlareRenderer& operator=(const LensFlareRenderer&) = delete;

    void reloadShaders();

    // sceneDepth: VoxelRenderer::depthTexture() (reversed Z). cloudTransmittance: the cloud
    // renderer's low-resolution output for this frame (CloudRenderer::transmittanceTexture(), alpha =
    // transmittance), or 0 for none. Draws into the bound framebuffer, which must be screenSize.
    void render(const Camera& camera, float aspect, const VoxelRenderSettings& lighting, const LensFlareSettings& settings,
                unsigned sceneDepth, unsigned cloudTransmittance, glm::ivec2 screenSize);

    int elementsDrawn() const { return m_drawn; }

private:
    struct GpuElement {
        glm::vec4 centerHalf; // xy NDC center, zw NDC half size
        glm::vec4 color;      // rgb, a intensity
        glm::vec4 params;     // x shape, y sides, z softness, w rotation
    };

    Shader m_visShader, m_flareShader;
    unsigned m_vao = 0, m_buffer = 0;
    size_t m_capacity = 0;
    unsigned m_visTex = 0, m_visFbo = 0;
    bool m_visValid = false;
    std::chrono::steady_clock::time_point m_lastFrame{};
    std::vector<GpuElement> m_upload;
    int m_drawn = 0;
};

} // namespace voxel
