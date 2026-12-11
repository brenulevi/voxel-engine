#pragma once
#include "voxel/render/Shader.h"
#include <array>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>

namespace voxel {

class VoxelObject;
class Terrain;
class ParticleSystem;
class Camera;
class GpuVolume;
class CloudRenderer;
struct CloudSettings;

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
    // Static casters (static bodies, terrain) are cached per cascade and only redrawn when the
    // cascade box, the sun or one of them changed; dynamic bodies are drawn over the cache. The box
    // is made shadowCacheMargin bigger and only moves when the camera drifts that far.
    bool shadowCache = true;
    float shadowCacheMargin = 0.1f;
    int shadowCacheMaxRedraws = 1; // cascades 1+ redrawn per frame at most (0 = no limit)
    // Cascades 2+ (beyond ~17 m) redraw for changed casters (far tiles regenerating as you move) at
    // most every this many frames; a moved box or sun still redraws at once. 0 = no limit.
    int shadowFarRedrawFrames = 8;

    // Point lights
    bool pointLights = true;
    bool emissiveLights = true;     // Light-material voxels cast light
    float emissiveIntensity = 1.2f; // per light voxel
    bool pointShadows = true;
    int maxShadowedLights = 4;      // the most important lights get cube shadow maps
    int pointShadowSize = 512;      // per cube face
    float pointShadowDistance = 150.0f; // lights farther than this from the camera get no shadows
    bool clusteredLights = true;    // each pixel only tests the lights of its cluster
    bool glassTint = true;          // light passing through glass takes its color
    bool seeThroughGlass = true;    // glass is drawn transparent over the scene
    bool glassRefraction = true;    // the view through glass is bent (screen space)

    // Ambient occlusion

    bool ambientOcclusion = true; // per-voxel corner AO inside each object
    bool ssao = true;             // screen-space AO between objects and the ground
    float ssaoRadius = 0.6f;      // meters
    float ssaoStrength = 1.6f;
    // SSAO at half resolution, upsampled with depth-aware weights; with ssaoTemporal it is also
    // accumulated over frames (last frame's AO reprojected, rejected where depth or normal don't
    // match), so each frame adds ssaoTemporalBlend of fresh, differently rotated samples.
    bool ssaoHalfRes = true;
    bool ssaoTemporal = true;
    float ssaoTemporalBlend = 0.15f;
    bool showAO = false;

    bool drawSky = true;
    bool drawGround = true;
    bool showNormals = false;

    // Profiling. gpuTimers times each pass on the GPU (results show up in VoxelRenderStats one or
    // two frames late, so reading them never stalls). farTerrainShadows = false is a test switch:
    // far terrain tiles then cast no sun shadows at all.
    bool gpuTimers = false;
    bool farTerrainShadows = true;
    // Early depth testing for the raymarched boxes: front faces + conservative depth, front to back.
    bool earlyZ = true;
    // Empty-space skipping in the raymarch (coarse occupancy bricks). Off = plain per-voxel DDA.
    bool skipEmpty = true;
    // Far terrain under the near tiles. Far tiles lying wholly over loaded, fully shown near tiles
    // are not drawn in the main pass (cullHiddenFarTerrain), and terrain fragments whose hit would
    // be thrown away (far tile under a near tile, near tile dithered out) skip the raymarch
    // (terrainEarlyTest). Neither changes the image.
    bool cullHiddenFarTerrain = true;
    bool terrainEarlyTest = true;
    // Diagnostic: replays the main pass counting what fragments do (VoxelRenderStats::fragCounts).
    // Slow (a GPU readback per frame); for measurements only.
    bool countFragments = false;
    // Coarse depth pre-pass: the draw list is raymarched at 1/coarseDepthDiv of the resolution first
    // (bricks only, no shading) into a conservative "nothing before this distance" per pixel, and
    // the main pass starts its rays there. Never skips a real hit (see voxel_coarse.frag). Off by
    // default: with empty-space skipping the steps it saves are cheap, and it cost more than it saved.
    bool coarseDepth = false;
    int coarseDepthDiv = 4;
    // Sun cascades 1+ take terrain shadows from the far tiles (20-40 cm voxels) instead of the 10 cm
    // near tiles; cascade 0 keeps the near tiles. The far casters are pushed coarseShadowBias far
    // voxels away from the sun, so the near ground under them doesn't shadow itself. Near tiles
    // streaming in then no longer invalidate the cached cascades 1+ either.
    bool coarseTerrainShadows = true;
    float coarseShadowBias = 1.5f;
    // New voxel volumes uploaded per frame: at most this many ms of CPU (0 = all at once). At least
    // one goes up every frame; edits to volumes already on the GPU are never held back.
    float uploadBudgetMs = 2.0f;

    // Voxel waves on see-through water (Material::Water). The surface of each water column moves
    // down and back up in whole voxels, so waves stay blocky like everything else: the stored
    // water level is the crest, troughs go down to 2 * amplitude below it. How much a water voxel
    // takes part is its palette color's alpha (255 = full waves, 0 = calm), so a game can give its
    // sea big waves and its ponds none. Far, opaque water (WaterSurface) stays flat.
    struct Waves {
        bool enabled = true;
        float amplitude = 0.4f;   // m, half the crest-to-trough height
        float wavelength = 14.0f; // m, of the longest of the four wave trains
        float speed = 1.0f;       // 1 = deep-water speed for each wavelength
        glm::vec2 direction{1.0f, 0.3f}; // where the waves travel (x, z)
        float foam = 0.6f;        // white voxels on the crests, 0 = none
        float time = 0.0f;        // s; the game advances it
    } waves;
};

// The wave height the renderer draws at world (x, z): -1 trough .. 1 crest (same formula as the
// shaders). A water voxel of strength k (palette alpha / 255) has its surface at
// storedLevel - amplitude * k * (1 - waveHeight). For spray on crests, floating things, etc.
float waveHeight(const VoxelRenderSettings::Waves& waves, glm::vec2 xz);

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
    int particlesDrawn = 0;
    int lights = 0;         // point lights used this frame (yours + emissive voxels)
    int shadowedLights = 0;
    int terrainLodDrawn = 0; // far terrain voxel tiles in the draw list
    size_t bytesUploaded = 0; // this frame

    // Draw counts per pass (always filled).
    int farObjectsDrawn = 0;                     // of objectsDrawn (main pass, after frustum culling)
    int shadowCascadesRedrawn = 0;               // sun cascades whose static cache was redrawn this frame
    int pointShadowFacesRendered = 0;            // cube faces re-rendered this frame (the rest were cached)
    int insideObjectsDrawn = 0;                  // of objectsDrawn: boxes around the camera (no early Z)
    int pointShadowDraws = 0;                    // objects drawn into point shadow faces (opaque pass)
    int shadowCascadeDrawn[4] = {0, 0, 0, 0};    // objects drawn into each sun cascade (opaque pass)
    int shadowCascadeFarDrawn[4] = {0, 0, 0, 0}; // ... of which far terrain tiles
    size_t voxelTextureBytes = 0;                // 3D voxel textures of everything in the draw list
    size_t farVoxelTextureBytes = 0;             // ... of which far terrain tiles
    size_t occupancyBytes = 0;                   // empty-space skipping bricks of everything in the draw list
    int farObjectsCulled = 0;                    // far tiles left out of the main pass (cullHiddenFarTerrain)
    size_t coarseBytes = 0;                      // coarse depth pre-pass target
    // CPU side of uploads this frame: time in upload() (voxels, occupancy, emissive), of which
    // occupancy building; volumes created, edited, and new ones held back by uploadBudgetMs.
    float uploadMs = 0.0f, occupancyMs = 0.0f;
    int uploadsNew = 0, uploadsEdited = 0, uploadsDeferred = 0, uploadsPrepared = 0;
    float deleteMs = 0.0f; int volumesDeleted = 0; // retired GPU volumes deleted this frame (GpuVolume::retire)

    // With VoxelRenderSettings::countFragments, per terrain role (0 objects, 1 near tiles, 2 far
    // tiles), this frame: kFragCount* below. Steps are DDA loop iterations.
    enum { kFragShaded, kFragEarlyZ, kFragMiss, kFragLateReject, kFragEarlyReject, kFragWritten, kFragSteps,
           kFragLateRejectSteps, kFragCoarseReject, kFragUnused, kFragSlots };
    bool fragCountsValid = false;
    uint32_t fragCounts[3][kFragSlots] = {};

    // GPU time per pass in ms (only with VoxelRenderSettings::gpuTimers; from a frame or two ago).
    bool gpuValid = false;
    float gpuShadowCascadeMs[4] = {0, 0, 0, 0};
    float gpuShadowMs = 0.0f; // all sun cascades
    float gpuPointShadowMs = 0.0f;
    float gpuClusterMs = 0.0f;
    float gpuCoarseMs = 0.0f; // coarse depth pre-pass
    float gpuMainMs = 0.0f;   // opaque voxel pass (incl. target clears)
    float gpuSkyGroundMs = 0.0f;
    float gpuGlassMs = 0.0f;
    float gpuSsaoMs = 0.0f;   // SSAO + blur
    float gpuCompositeMs = 0.0f;
    float gpuTotalMs = 0.0f;  // whole render(), uploads included (timestamps)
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

    // Draw this terrain's far voxel tiles too (nullptr = none). Its near tiles are ordinary
    // objects and come in through `objects`. The renderer doesn't own the terrain.
    void setTerrain(const Terrain* terrain) { m_terrain = terrain; }
    // Voxel particles drawn with the scene (lit, shadowed, under the water and glass). Null = none.
    void setParticles(const ParticleSystem* particles) { m_particles = particles; }
    // Clouds drawn by this renderer, inside the frame: render() raymarches them after the scene
    // and glass, and the composite layers them in order (scene, clouds behind glass, glass, clouds
    // in front), so glass in front of clouds (a canopy, a window) still shows. Both must outlive
    // the renderer or be reset with nullptr. Call CloudRenderer::prepare() before render().
    void setClouds(CloudRenderer* clouds, const CloudSettings* settings) {
        m_clouds = clouds;
        m_cloudSettings = settings;
    }

    // Builds the CPU side of the object's first upload (occupancy bricks, emissive clusters) now,
    // on the calling thread (any thread: no GL calls), so render() only has to copy it to the GPU.
    // Wasted, not wrong, if the object changes before it is uploaded.
    static void prepare(VoxelObject& object);

    const VoxelRenderStats& stats() const { return m_stats; }
    unsigned depthTexture() const { return m_depth; } // reversed-Z scene depth of the last render()

    // CPU time spent building occupancy bricks since start, per role (0 objects, 1 near terrain,
    // 2 far terrain): full builds (new volume or palette change) and partial ones (edited chunks).
    struct OccupancyTiming {
        double fullMs = 0.0, partialMs = 0.0;
        int fullBuilds = 0, partialBuilds = 0, partialChunks = 0;
    };
    const std::array<OccupancyTiming, 3>& occupancyTiming() const { return m_occTiming; }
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
    void updateOccupancy(VoxelObject& object, bool all);
    void ensureNearOpaque(GpuVolume& gpu);
    void gatherLights(std::span<const std::unique_ptr<VoxelObject>> objects, std::span<const PointLight> lights,
                      const Camera& camera, float aspect, const VoxelRenderSettings& settings, float alpha);
    void renderPointShadows(std::span<const std::unique_ptr<VoxelObject>> objects, float alpha);
    void ensureSceneTargets(int width, int height);
    void renderShadows(std::span<VoxelObject* const> objects, const Camera& camera, float aspect,
                       const VoxelRenderSettings& settings, float alpha);
    void setLightingUniforms(Shader& s, const VoxelRenderSettings& settings, const Camera& camera);
    void setTerrainFadeUniforms(Shader& s) const;
    void renderParticles(const VoxelRenderSettings& s, const Camera& camera, const glm::mat4& viewProj);
    void renderGlass(std::span<const std::unique_ptr<VoxelObject>> objects, const glm::mat4& viewProj,
                     const VoxelRenderSettings& settings, const Camera& camera, float alpha);
    void updateTileMask(const Camera& camera);
    bool farTileHidden(const VoxelObject& o, const glm::mat4& model) const;
    void buildLightClusters(const Camera& camera, float aspect, const VoxelRenderSettings& settings);

    // GPU timers: kQuerySlots frames of queries in flight; a slot is read when it comes round again.
    enum GpuTimer {
        kTimerCascade0, kTimerCascade1, kTimerCascade2, kTimerCascade3, kTimerPointShadows, kTimerClusters,
        kTimerCoarse, kTimerMain, kTimerSkyGround, kTimerGlass, kTimerSsao, kTimerComposite,
        kTimerCount
    };
    static constexpr int kQuerySlots = 3;
    static constexpr int kQueriesPerSlot = kTimerCount + 2; // + begin/end timestamps
    void beginTimer(int timer);
    void endTimer();
    void collectTimers();
    bool m_timersOn = false;
    int m_querySlot = 0;
    unsigned m_queries[kQuerySlots][kQueriesPerSlot] = {};
    bool m_queryUsed[kQuerySlots][kQueriesPerSlot] = {};
    float m_gpuMs[kTimerCount] = {};
    float m_gpuTotalMs = 0.0f;
    bool m_gpuValid = false;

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
    Shader m_frontShader; // main pass for boxes the camera is outside of (front faces, early Z)
    Shader m_shadowFrontShader; // sun shadow pass with conservative depth (early Z)
    Shader m_countShader;       // diagnostic replay of the main pass (countFragments)
    Shader m_coarseShader;      // coarse depth pre-pass
    unsigned m_coarseFbo = 0, m_coarseTex = 0;
    glm::ivec2 m_coarseSize{0};
    unsigned m_fragCounterBuffer = 0, m_softDepth = 0;
    unsigned m_cubeVao = 0, m_cubeVbo = 0, m_cubeEbo = 0;
    unsigned m_emptyVao = 0;
    // Shadow cascades: one depth texture array, one layer per cascade.
    unsigned m_shadowFbo = 0, m_shadowDepth = 0, m_shadowTint = 0; // tint: light color after glass
    unsigned m_shadowCacheDepth = 0, m_shadowCacheTint = 0;       // static casters only (see shadowCache)
    struct CascadeCache {
        bool staticValid = false;
        glm::vec3 lc{0.0f};       // light-space center (snapped x, y)
        float radius = 0.0f, texel = 0.0f;
        glm::mat4 viewProj{1.0f}; // the box the cached content was drawn with
        int age = 0;              // frames this cascade has waited for a redraw
        int sinceRedraw = 0;      // frames since it was last redrawn
        glm::vec3 sunDir{0.0f};
        uint64_t hash = 0;        // of the box and of the static casters in it
    };
    CascadeCache m_cascadeCache[kCascades];
    void invalidateShadowCache() { for (auto& c : m_cascadeCache) c = {}; }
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
    // Cube shadow faces are only re-rendered when what they see changed: per slot and face, a hash
    // of the light and of every object in the face (id, voxel version, transform).
    struct PointShadowCache {
        bool valid = false;
        uint64_t faceHash[6] = {};
    };
    PointShadowCache m_pointShadowCache[kMaxShadowedLights];
    bool m_pointShadowGlassTint = true;
    void invalidatePointShadows() { for (auto& c : m_pointShadowCache) c.valid = false; }
    bool m_glassTint = true;
    bool m_skipEmpty = true;
    bool m_nearOpaqueBits = false; // keep occupancy bit 2 up to date (coarse depth pre-pass is on)
    bool m_pointShadowSkipEmpty = true;

    // Terrain: far tiles are drawn with the scene; the mask marks loaded near tiles.
    const Terrain* m_terrain = nullptr;
    const ParticleSystem* m_particles = nullptr;
    Shader m_particleShader;
    unsigned m_particleBuffer = 0;
    size_t m_particleCapacity = 0; // particles m_particleBuffer holds
    std::vector<VoxelObject*> m_drawList;
    unsigned m_tileMask = 0;
    glm::ivec2 m_maskOrigin{0};
    static constexpr int kTileMaskSize = 64;

    // Scene buffers (direct, ambient, normal, depth) and AO targets.
    unsigned m_sceneFbo = 0, m_direct = 0, m_ambient = 0, m_normal = 0, m_depth = 0;
    unsigned m_aoFbo = 0, m_ao = 0, m_aoBlurFbo = 0, m_aoBlur = 0;
    // AO targets are at full or half resolution (ssaoHalfRes). The temporal history ping-pongs:
    // RGBA16F (AO, view depth, octahedral normal) per AO texel.
    unsigned m_aoHist[2] = {}, m_aoHistFbo[2] = {};
    int m_aoHistIndex = 0;
    bool m_aoHistValid = false;
    glm::ivec2 m_aoSize{0};
    int m_aoScale = 0; // full-resolution pixels per AO texel (1 or 2)
    glm::mat4 m_prevViewProj{1.0f};
    uint32_t m_frameIndex = 0;
    Shader m_ssaoTemporalShader;
    void ensureAoTargets(int scale);
    unsigned m_glassFbo = 0, m_glassRadiance = 0, m_glassTransmittance = 0, m_glassRefract = 0, m_glassDepth = 0;
    CloudRenderer* m_clouds = nullptr;
    const CloudSettings* m_cloudSettings = nullptr;
    int m_width = 0, m_height = 0;
    glm::vec3 m_ssaoKernel[16]{};
    VoxelRenderStats m_stats;
    std::array<OccupancyTiming, 3> m_occTiming{};
};

} // namespace voxel
