#pragma once
#include "voxel/render/Shader.h"
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>

namespace voxel {

class VoxelObject;
class Terrain;
class Camera;

struct VoxelRenderSettings {
    // Sun and sky (linear HDR colors).
    glm::vec3 sunDirection = glm::normalize(glm::vec3(0.45f, 0.8f, 0.35f)); // toward the sun
    glm::vec3 sunColor{2.4f, 2.2f, 1.95f};
    glm::vec3 skyColor{0.22f, 0.42f, 0.85f};
    glm::vec3 horizonColor{0.55f, 0.65f, 0.80f};
    glm::vec3 groundBounceColor{0.16f, 0.14f, 0.12f};
    float exposure = 0.8f;
    // Height fog: `fogDensity` per meter at y = 0, thinning by e every 1 / fogHeightFalloff meters
    // up. The defaults let you see across an 8 km map, and farther from high up.
    float fogDensity = 0.0004f;
    float fogHeightFalloff = 0.004f;

    // Shadows: cascaded shadow maps from the sun.
    bool shadows = true;
    int shadowMapSize = 2048;     // per cascade
    float shadowDistance = 150.0f; // meters from the camera that receive shadows
    float cascadeSplitLambda = 0.8f; // 0 = even splits, 1 = logarithmic (more detail up close)
    bool showCascades = false;
    bool selfShadows = false;     // extra exact shadow ray inside each object

    // Point lights
    bool pointLights = true;
    bool emissiveLights = true;     // Light-material voxels cast light
    float emissiveIntensity = 1.2f; // per light voxel
    bool pointShadows = true;
    int maxShadowedLights = 4;      // the most important lights get cube shadow maps
    int pointShadowSize = 512;      // per cube face
    bool clusteredLights = true;    // each pixel only tests the lights of its cluster
    bool glassTint = true;          // light passing through glass takes its color
    bool seeThroughGlass = true;    // glass is drawn transparent over the scene
    bool glassRefraction = true;    // the view through glass is bent (screen space)

    // Ambient occlusion

    bool ambientOcclusion = true; // per-voxel corner AO inside each object
    bool ssao = true;             // screen-space AO between objects and the ground
    float ssaoRadius = 0.6f;      // meters
    float ssaoStrength = 1.6f;
    bool showAO = false;

    bool drawSky = true;
    bool drawGround = true;
    bool showNormals = false;
};

// A point light. Lights from Light-material voxels are added automatically by the renderer.
struct PointLight {
    glm::vec3 position{0.0f};
    glm::vec3 color{1.0f, 0.85f, 0.6f}; // linear
    float intensity = 10.0f;            // brightness at 1 m
    float range = 12.0f;                // meters; light fades to zero here
    bool castShadows = true;
};

struct VoxelRenderStats {
    int objectsDrawn = 0;
    int lights = 0;         // point lights used this frame (yours + emissive voxels)
    int shadowedLights = 0;
    int terrainLodDrawn = 0; // far terrain mesh tiles drawn
    size_t bytesUploaded = 0; // this frame
};

// Draws VoxelObjects by rasterizing each object's bounding box and raymarching its
// 3D texture (DDA) in the fragment shader. Writes real depth, so it mixes with
// regular rasterized geometry. Also draws the sky, the ground plane and the sun shadow map.
class VoxelRenderer {
public:
    explicit VoxelRenderer(const std::string& shaderDir);
    ~VoxelRenderer();
    VoxelRenderer(const VoxelRenderer&) = delete;
    VoxelRenderer& operator=(const VoxelRenderer&) = delete;

    void reloadShaders();

    // Uploads any changed voxels/palettes, renders the shadow map, then the scene into the
    // currently bound framebuffer/viewport. alpha interpolates between fixed-step transforms.
    void render(std::span<const std::unique_ptr<VoxelObject>> objects, std::span<const PointLight> lights,
                const Camera& camera, float aspect, const VoxelRenderSettings& settings, float alpha = 1.0f);

    // Draw this terrain's far mesh too (nullptr = none). The terrain's voxel tiles are ordinary
    // objects and come in through `objects`. The renderer doesn't own the terrain.
    void setTerrain(const Terrain* terrain) { m_terrain = terrain; }

    const VoxelRenderStats& stats() const { return m_stats; }
    static constexpr int kCascades = 4;
    static constexpr int kMaxLights = 1024;
    static constexpr int kClusterCount = 16 * 9 * 24; // must match lights.glsl
    static constexpr int kMaxLightsPerCluster = 128;
    static constexpr int kMaxShadowedLights = 8;

private:
    void upload(VoxelObject& object);
    void ensureShadowMap(int size);
    void ensurePointShadows(int size);
    void updateEmissive(VoxelObject& object, bool all);
    void gatherLights(std::span<const std::unique_ptr<VoxelObject>> objects, std::span<const PointLight> lights,
                      const Camera& camera, const VoxelRenderSettings& settings, float alpha);
    void renderPointShadows(std::span<const std::unique_ptr<VoxelObject>> objects, float alpha);
    void ensureSceneTargets(int width, int height);
    void renderShadows(std::span<const std::unique_ptr<VoxelObject>> objects, const Camera& camera, float aspect,
                       const VoxelRenderSettings& settings, float alpha);
    void setLightingUniforms(Shader& s, const VoxelRenderSettings& settings, const Camera& camera);
    void renderGlass(std::span<const std::unique_ptr<VoxelObject>> objects, const glm::mat4& viewProj,
                     const VoxelRenderSettings& settings, const Camera& camera, float alpha);
    void syncTerrainLod();
    void drawTerrainLod(const glm::mat4& viewProj, const VoxelRenderSettings& settings, const Camera& camera);
    void buildLightClusters(const Camera& camera, float aspect, const VoxelRenderSettings& settings);

    Shader m_shader;
    Shader m_shadowShader;
    Shader m_skyShader;
    Shader m_groundShader;
    Shader m_pointShadowShader;
    Shader m_ssaoShader;
    Shader m_blurShader;
    Shader m_compositeShader;
    Shader m_clusterShader; // compute
    Shader m_glassShader;
    Shader m_terrainShader;
    unsigned m_cubeVao = 0, m_cubeVbo = 0, m_cubeEbo = 0;
    unsigned m_emptyVao = 0;
    // Shadow cascades: one depth texture array, one layer per cascade.
    unsigned m_shadowFbo = 0, m_shadowDepth = 0, m_shadowTint = 0; // tint: light color after glass
    int m_shadowSize = 0;
    glm::mat4 m_lightViewProj[kCascades]{};
    glm::vec4 m_cascadeSplits{0.0f};
    glm::vec4 m_cascadeTexelWorld{0.0f};

    // Point lights: GPU buffer + cube shadow map array (6 layers per shadowed light).
    struct GpuLight {
        glm::vec4 posRange;        // xyz world position, w range
        glm::vec4 colorIntensity;  // rgb color, a intensity
        glm::vec4 params;          // x shadow slot (-1 none), y min shadow distance (m)
        glm::vec4 pad;
    };
    std::vector<GpuLight> m_frameLights;
    unsigned m_lightBuffer = 0;
    unsigned m_clusterCounts = 0, m_clusterLights = 0; // per-cluster light lists
    glm::mat4 m_clusterView{1.0f};
    glm::vec2 m_clusterTan{1.0f}, m_clusterDepth{0.1f, 100.0f};
    unsigned m_pointShadowFbo = 0, m_pointShadowDepth = 0, m_pointShadowTint = 0;
    int m_pointShadowSize = 0;
    bool m_glassTint = true;

    // Far terrain mesh: one vertex buffer per LOD tile, one shared index buffer.
    struct LodGpu { unsigned vao = 0, vbo = 0; uint64_t id = 0; glm::vec3 center{0.0f}; float radius = 0.0f; };
    const Terrain* m_terrain = nullptr;
    std::unordered_map<uint64_t, LodGpu> m_lodGpu;
    unsigned m_lodEbo = 0;
    int m_lodIndexCount = 0;
    unsigned m_tileMask = 0;
    static constexpr int kTileMaskSize = 64;

    // Scene buffers (direct, ambient, normal, depth) and AO targets.
    unsigned m_sceneFbo = 0, m_direct = 0, m_ambient = 0, m_normal = 0, m_depth = 0;
    unsigned m_aoFbo = 0, m_ao = 0, m_aoBlurFbo = 0, m_aoBlur = 0;
    unsigned m_glassFbo = 0, m_glassRadiance = 0, m_glassTransmittance = 0, m_glassRefract = 0;
    int m_width = 0, m_height = 0;
    glm::vec3 m_ssaoKernel[16]{};
    VoxelRenderStats m_stats;
};

} // namespace voxel
