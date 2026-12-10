#pragma once
#include "voxel/render/Shader.h"
#include <string>
#include <glm/glm.hpp>

namespace voxel {

class Camera;
struct VoxelRenderSettings;

// One layer of voxel clouds: a grid of big voxels (kGridXZ x gridY x kGridXZ cells of `voxelSize`
// meters) that repeats forever in x and z and drifts with the wind.
struct CloudLayerSettings {
    bool enabled = true;
    float baseHeight = 900.0f; // bottom of the layer (m)
    float voxelSize = 40.0f;   // edge of one cloud voxel (m)
    float coverage = 0.45f;    // 0 = clear, 1 = overcast
    float density = 0.05f;     // extinction per meter inside a full voxel
    float seed = 0.0f;
    float cumulonimbus = 0.0f; // convective layer only: chance of a storm tower in each 64-voxel cell
    float windScale = 1.0f;    // multiplies CloudSettings::wind (high clouds move faster)
};

// The cloud layers, low to high. They shouldn't overlap in height.
enum CloudLayer { kCloudStratus, kCloudConvective, kCloudCirrus, kCloudLayerCount };

struct CloudSettings {
    bool enabled = true;
    // Heights are kept low enough for the trainer (about 5 m/s climb) to reach and fly through.
    // Stratus: a flat, low grey sheet with holes (overcast days).
    CloudLayerSettings stratus{false, 250.0f, 40.0f, 0.6f, 0.03f, 0.0f, 0.0f, 0.8f};
    // Convective: cumulus puffs, plus cumulonimbus towers (dark bases, anvil tops) up to ~6 km.
    CloudLayerSettings convective{true, 400.0f, 60.0f, 0.45f, 0.04f, 0.0f, 0.06f, 1.0f};
    // Cirrus: thin, wispy streaks high up.
    CloudLayerSettings cirrus{true, 3000.0f, 60.0f, 0.5f, 0.004f, 0.0f, 0.0f, 2.5f};

    glm::vec2 wind{10.0f, 4.0f};  // m/s in x, z
    float maxDistance = 40000.0f; // clouds fade out towards this distance (m)
    int resolutionDiv = 2;        // raymarch at 1/div of the screen size, then upsample
    bool faceShading = true;      // sunlit / shaded voxel faces, so the blocks read as voxels
    float ambient = 1.0f;         // sky light strength inside the clouds
    float silverLining = 0.5f;    // forward scattering towards the sun
    bool shadows = true;          // clouds shade the sunlight on everything below them
    float shadowStrength = 0.85f; // 1 = thick clouds block all direct sun

    CloudLayerSettings& layer(int i) { return i == kCloudStratus ? stratus : i == kCloudConvective ? convective : cirrus; }
    const CloudLayerSettings& layer(int i) const { return const_cast<CloudSettings*>(this)->layer(i); }
};

// Draws the cloud layers over the frame the VoxelRenderer just composited. Per layer: generates the
// voxel grid and its empty-space bricks (compute), bakes how much sunlight reaches each voxel
// (compute, only when the sun or the clouds change), then one raymarch at low resolution against
// the scene depth, upsampled depth-aware and blended over the current framebuffer.
//
// Cloud shadows: prepare() binds uniform block 5 and textures 24..26, which lighting.glsl reads in
// sunShadow(), so call it every frame before VoxelRenderer::render.
class CloudRenderer {
public:
    static constexpr int kGridXZ = 256;
    static constexpr int kGridY[kCloudLayerCount] = {6, 80, 3}; // must match the generator's layouts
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

    // After VoxelRenderer::render. sceneDepth: its reversed-Z depth texture (screen size). Draws into
    // the currently bound framebuffer, which must be `screenSize`.
    void render(const Camera& camera, float aspect, const VoxelRenderSettings& lighting, const CloudSettings& settings,
                unsigned sceneDepth, glm::ivec2 screenSize);

    float gpuMs() const { return m_gpuMs; } // last measured GPU time of render(), ms
    void setGpuTimer(bool on) { m_timerOn = on; }

private:
    void ensureTargets(glm::ivec2 size);
    glm::vec3 layerOrigin(int i, const CloudSettings& s) const;

    struct Layer {
        unsigned density = 0, light = 0, bricks = 0; // R8, RG16F (sun, up optical depth), R8 (max density per 8^3)
        bool genValid = false, lightValid = false;
        float genCoverage = -1.0f, genSeed = -1.0f, genCb = -1.0f;
        glm::vec3 lightSun{0.0f};
        glm::vec2 windOffset{0.0f}; // meters, wrapped to one tile
    };
    Layer m_layers[kCloudLayerCount];

    Shader m_genShader, m_brickShader, m_lightShader, m_marchShader, m_upsampleShader;
    unsigned m_fbo = 0, m_color = 0, m_depth = 0; // low-res targets: RGBA16F (light, transmittance), R32F distance
    glm::ivec2 m_size{0};
    unsigned m_vao = 0;
    unsigned m_shadowUbo = 0;

    bool m_timerOn = false;
    unsigned m_queries[3] = {};
    bool m_queryUsed[3] = {};
    int m_querySlot = 0;
    float m_gpuMs = 0.0f;
};

} // namespace voxel
