#pragma once
#include "voxel/render/Shader.h"
#include <string>
#include <glm/glm.hpp>

namespace voxel {

class Camera;
struct VoxelRenderSettings;

// One layer of voxel clouds: a grid of big voxels (gridXZ x gridY x gridXZ cells of `voxelSize`
// meters). Sky layers repeat forever in x and z and drift with the wind; the storm is one cloud.
struct CloudLayerSettings {
    bool enabled = true;
    float baseHeight = 900.0f; // bottom of the layer (m)
    float voxelSize = 40.0f;   // edge of one cloud voxel (m)
    float coverage = 0.45f;    // 0 = clear, 1 = overcast (storm: 0..1 = small..big tower)
    float density = 0.05f;     // extinction per meter inside a full voxel
    float seed = 0.0f;
    float windScale = 1.0f;    // multiplies CloudSettings::wind (high clouds move faster)
};

// The cloud layers. Stratus, cumulus and cirrus are repeating sky layers, low to high; the storm is a
// single cumulonimbus at CloudSettings::stormCenter (it may cross the others in height).
enum CloudLayer { kCloudStratus, kCloudCumulus, kCloudCirrus, kCloudStorm, kCloudLayerCount };

struct CloudSettings {
    bool enabled = true;
    // Default layers; a game sets its own (e.g. from weather presets).
    // Stratus: a flat, low grey sheet with holes.
    CloudLayerSettings stratus{false, 250.0f, 40.0f, 0.6f, 0.03f, 0.0f, 0.8f};
    // Cumulus: fair-weather puffs.
    CloudLayerSettings cumulus{true, 400.0f, 40.0f, 0.4f, 0.06f, 0.0f, 1.0f};
    // Cirrus: thin, wispy streaks high up.
    CloudLayerSettings cirrus{true, 3000.0f, 60.0f, 0.5f, 0.004f, 0.0f, 2.5f};
    // Storm: one cumulonimbus (towering, dark base, anvil top) up to ~5 km. It stays put.
    CloudLayerSettings storm{false, 400.0f, 60.0f, 0.7f, 0.04f, 0.0f, 0.0f};
    glm::vec2 stormCenter{0.0f}; // world x, z

    glm::vec2 wind{10.0f, 4.0f};  // m/s in x, z
    float maxDistance = 40000.0f; // clouds fade out towards this distance (m)
    int resolutionDiv = 2;        // raymarch at 1/div of the screen size, then upsample
    bool faceShading = true;      // sunlit / shaded voxel faces, so the blocks read as voxels
    float ambient = 1.0f;         // sky light strength inside the clouds
    float silverLining = 0.5f;    // forward scattering towards the sun
    bool shadows = true;          // clouds shade the sunlight on everything below them
    float shadowStrength = 0.85f; // 1 = thick clouds block all direct sun

    CloudLayerSettings& layer(int i) {
        return i == kCloudStratus ? stratus : i == kCloudCumulus ? cumulus : i == kCloudCirrus ? cirrus : storm;
    }
    const CloudLayerSettings& layer(int i) const { return const_cast<CloudSettings*>(this)->layer(i); }
};

// Raymarches the cloud layers for the VoxelRenderer, which layers them into its frame
// (VoxelRenderer::setClouds). Per layer: generates the voxel grid and its empty-space bricks
// (compute), bakes how much sunlight reaches each voxel (compute, only when the sun or the clouds
// change), then one raymarch at low resolution against the scene depth, split at the nearest glass:
// the clouds behind the glass and those in front of it come out separately, so the composite can
// put the glass between them (glass in front of clouds stays visible).
//
// Cloud shadows: prepare() binds uniform block 5 and textures 24..27, which lighting.glsl reads in
// sunShadow(), so call it every frame before VoxelRenderer::render.
class CloudRenderer {
public:
    static constexpr int kGridXZ[kCloudLayerCount] = {256, 256, 256, 128};
    static constexpr int kGridY[kCloudLayerCount] = {6, 16, 3, 80}; // must match the generator's layouts
    static constexpr bool kTiled[kCloudLayerCount] = {true, true, true, false};
    static constexpr int kShadowBlockBinding = 5;
    static constexpr int kShadowTextureUnit = 24;

    explicit CloudRenderer(const std::string& shaderDir);
    ~CloudRenderer();
    CloudRenderer(const CloudRenderer&) = delete;
    CloudRenderer& operator=(const CloudRenderer&) = delete;

    void reloadShaders();
    void update(float dt, const CloudSettings& settings); // wind

    // Before VoxelRenderer::render: (re)bakes what changed and binds the cloud shadow data.
    void prepare(const VoxelRenderSettings& lighting, const CloudSettings& settings);

    // The low-resolution cloud image of this frame: rgb = in-scattered light (HDR, premultiplied),
    // a = transmittance, for the clouds behind the nearest glass (all of them where there is no
    // glass) and in front of it; the scene distance each pixel marched to; and the size.
    struct Image {
        unsigned back = 0, front = 0, dist = 0;
        glm::ivec2 size{0};
    };

    // Called by VoxelRenderer::render (see VoxelRenderer::setClouds) after its scene and glass
    // passes. sceneDepth and glassDepth (nearest glass, 0 = none) are reversed Z at screenSize.
    // Returns false (and draws nothing) when there are no clouds to draw.
    bool march(const Camera& camera, float aspect, const VoxelRenderSettings& lighting, const CloudSettings& settings,
               unsigned sceneDepth, unsigned glassDepth, glm::ivec2 screenSize);
    const Image& image() const { return m_image; }

    // This frame's total cloud transmittance at low resolution (R16F, r = how much shows through all
    // the clouds up to the scene, same screen mapping as the frame), or 0 if march() drew none. For
    // effects that need to know what the clouds hide, like distant lights or the sun's lens flare.
    unsigned transmittanceTexture() const { return m_drewThisFrame ? m_trans : 0; }

    float gpuMs() const { return m_gpuMs; } // last measured GPU time of march(), ms
    void setGpuTimer(bool on) { m_timerOn = on; }

private:
    void ensureTargets(glm::ivec2 size);
    glm::vec3 layerOrigin(int i, const CloudSettings& s) const;

    struct Layer {
        unsigned density = 0, light = 0, bricks = 0; // R8, RG16F (sun, up optical depth), R8 (max density per 8^3)
        bool genValid = false, lightValid = false;
        float genCoverage = -1.0f, genSeed = -1.0f;
        glm::vec3 lightSun{0.0f};
        glm::vec2 windOffset{0.0f}; // meters, wrapped to one tile
    };
    Layer m_layers[kCloudLayerCount];

    Shader m_genShader, m_brickShader, m_lightShader, m_marchShader;
    // Low-res targets: RGBA16F behind / in front of the glass (light, transmittance), R32F distance,
    // R16F total transmittance.
    unsigned m_fbo = 0, m_back = 0, m_front = 0, m_depth = 0, m_trans = 0;
    Image m_image;
    glm::ivec2 m_size{0};
    unsigned m_vao = 0;
    unsigned m_shadowUbo = 0;

    bool m_drewThisFrame = false;
    bool m_timerOn = false;
    unsigned m_queries[3] = {};
    bool m_queryUsed[3] = {};
    int m_querySlot = 0;
    float m_gpuMs = 0.0f;
};

} // namespace voxel
