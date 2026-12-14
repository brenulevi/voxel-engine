#include "voxel/render/VoxelRenderer.h"
#include "voxel/render/CloudRenderer.h"
#include "voxel/world/Particles.h"
#include "voxel/render/Camera.h"
#include "voxel/render/GpuVolume.h"
#include "voxel/world/VoxelObject.h"
#include "voxel/world/Terrain.h"
#include "voxel/core/Log.h"
#include <glad/gl.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <initializer_list>
#include <string>
#include <vector>

namespace voxel {

GpuVolume::GpuVolume(glm::ivec3 d) : dims(d) {
    static uint64_t nextId = 1;
    id = nextId++;
    glCreateTextures(GL_TEXTURE_3D, 1, &voxelTexture);
    glTextureStorage3D(voxelTexture, 1, GL_R8UI, d.x, d.y, d.z);
    glTextureParameteri(voxelTexture, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(voxelTexture, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    glCreateTextures(GL_TEXTURE_2D, 1, &paletteTexture);
    glTextureStorage2D(paletteTexture, 1, GL_SRGB8_ALPHA8, 256, 1);
    glTextureParameteri(paletteTexture, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(paletteTexture, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    glCreateTextures(GL_TEXTURE_2D, 1, &materialTexture);
    glTextureStorage2D(materialTexture, 1, GL_RGBA8, 256, 1);
    glTextureParameteri(materialTexture, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(materialTexture, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    occDims = (d + 15) / 16 * 4;
    glCreateTextures(GL_TEXTURE_3D, 1, &occupancyTexture);
    glTextureStorage3D(occupancyTexture, kOccLevels, GL_R8UI, occDims.x, occDims.y, occDims.z);
    glTextureParameteri(occupancyTexture, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTextureParameteri(occupancyTexture, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(occupancyTexture, GL_TEXTURE_MAX_LEVEL, kOccLevels - 1);
    for (int l = 0; l < kOccLevels; ++l) {
        const glm::ivec3 ld = occLevelDims(l);
        occ[l].assign(size_t(ld.x) * ld.y * ld.z, 0);
    }
}

namespace {
struct Retired {
    std::unique_ptr<GpuVolume> volume;
    uint32_t frame;
};
std::vector<Retired> g_retired; // GL thread only
uint32_t g_retireFrame = 0;
} // namespace

void GpuVolume::retire(std::unique_ptr<GpuVolume> volume) {
    if (volume) g_retired.push_back({std::move(volume), g_retireFrame});
}

size_t GpuVolume::retiredCount() { return g_retired.size(); }

int GpuVolume::collectRetired(float budgetMs, bool all) {
    const uint32_t frame = g_retireFrame++;
    const auto t0 = std::chrono::steady_clock::now();
    size_t n = 0;
    while (n < g_retired.size()) {
        if (!all) {
            if (frame - g_retired[n].frame < kRetireFrames) break; // oldest first: the rest are newer
            const float spent = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (n > 0 && spent >= budgetMs) break;
        }
        g_retired[n].volume.reset();
        ++n;
    }
    g_retired.erase(g_retired.begin(), g_retired.begin() + std::ptrdiff_t(n));
    return int(n);
}

GpuVolume::~GpuVolume() {
    glDeleteTextures(1, &occupancyTexture);
    glDeleteTextures(1, &voxelTexture);
    glDeleteTextures(1, &paletteTexture);
    glDeleteTextures(1, &materialTexture);
}

namespace {
// Frustum planes of a view-projection matrix (Gribb-Hartmann), normalized, pointing inward.
// zeroToOne: clip depth 0..w (reversed-Z camera) instead of -w..w.
std::array<glm::vec4, 6> frustumPlanes(const glm::mat4& viewProj, bool zeroToOne) {
    const glm::mat4 mt = glm::transpose(viewProj);
    std::array<glm::vec4, 6> p = {mt[3] + mt[0], mt[3] - mt[0], mt[3] + mt[1], mt[3] - mt[1],
                                  zeroToOne ? mt[2] : mt[3] + mt[2], mt[3] - mt[2]};
    for (auto& q : p) q /= glm::length(glm::vec3(q));
    return p;
}
bool sphereVisible(const std::array<glm::vec4, 6>& planes, glm::vec3 c, float r) {
    for (const auto& p : planes)
        if (glm::dot(glm::vec3(p), c) + p.w < -r) return false;
    return true;
}
// FNV-1a over raw bytes, for the point shadow cache.
void hashBytes(uint64_t& h, const void* data, size_t n) {
    const auto* b = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
}
template <typename T> void hashValue(uint64_t& h, const T& v) { hashBytes(h, &v, sizeof(T)); }

// Unit cube [0,1]^3; scaled to the grid size in the vertex shader.
const float kCubeVerts[] = {0,0,0, 1,0,0, 1,1,0, 0,1,0, 0,0,1, 1,0,1, 1,1,1, 0,1,1};
const unsigned kCubeIdx[] = {
    0,2,1, 0,3,2,  4,5,6, 4,6,7,  0,1,5, 0,5,4,
    3,6,2, 3,7,6,  0,4,7, 0,7,3,  1,2,6, 1,6,5};
} // namespace

VoxelRenderer::VoxelRenderer(const std::string& shaderDir)
    : m_shader(shaderDir + "/voxel.vert", shaderDir + "/voxel.frag"),
      m_shadowShader(shaderDir + "/voxel.vert", shaderDir + "/voxel_shadow.frag"),
      m_skyShader(shaderDir + "/fullscreen.vert", shaderDir + "/sky.frag"),
      m_groundShader(shaderDir + "/ground.vert", shaderDir + "/ground.frag"),
      m_pointShadowShader(shaderDir + "/voxel.vert", shaderDir + "/voxel_point_shadow.frag"),
      m_ssaoShader(shaderDir + "/fullscreen.vert", shaderDir + "/ssao.frag"),
      m_blurShader(shaderDir + "/fullscreen.vert", shaderDir + "/ssao_blur.frag"),
      m_compositeShader(shaderDir + "/fullscreen.vert", shaderDir + "/composite.frag"),
      m_clusterShader(Shader::compute(shaderDir + "/light_cluster.comp")),
      m_glassShader(shaderDir + "/voxel.vert", shaderDir + "/voxel_glass.frag"),
      m_frontShader(shaderDir + "/voxel.vert", shaderDir + "/voxel_front.frag"),
      m_shadowFrontShader(shaderDir + "/voxel.vert", shaderDir + "/voxel_shadow_front.frag"),
      m_countShader(shaderDir + "/voxel.vert", shaderDir + "/voxel_count.frag"),
      m_coarseShader(shaderDir + "/voxel.vert", shaderDir + "/voxel_coarse.frag"),
      m_particleShader(shaderDir + "/particle.vert", shaderDir + "/particle.frag"),
      m_ssaoTemporalShader(shaderDir + "/fullscreen.vert", shaderDir + "/ssao_temporal.frag") {
    glCreateBuffers(1, &m_cubeVbo);
    glNamedBufferStorage(m_cubeVbo, sizeof(kCubeVerts), kCubeVerts, 0);
    glCreateBuffers(1, &m_cubeEbo);
    glNamedBufferStorage(m_cubeEbo, sizeof(kCubeIdx), kCubeIdx, 0);
    glCreateVertexArrays(1, &m_cubeVao);
    glVertexArrayVertexBuffer(m_cubeVao, 0, m_cubeVbo, 0, 3 * sizeof(float));
    glVertexArrayElementBuffer(m_cubeVao, m_cubeEbo);
    glEnableVertexArrayAttrib(m_cubeVao, 0);
    glVertexArrayAttribFormat(m_cubeVao, 0, 3, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(m_cubeVao, 0, 0);
    glCreateVertexArrays(1, &m_emptyVao);
    glCreateBuffers(1, &m_lightBuffer);
    glNamedBufferStorage(m_lightBuffer, kMaxLights * sizeof(GpuLight), nullptr, GL_DYNAMIC_STORAGE_BIT);
    // Which near terrain tiles are loaded around the camera, for the near/far terrain blend.
    {
        glCreateTextures(GL_TEXTURE_2D, 1, &m_tileMask);
        glTextureStorage2D(m_tileMask, 1, GL_R8, kTileMaskSize, kTileMaskSize);
        glTextureParameteri(m_tileMask, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTextureParameteri(m_tileMask, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glGenQueries(kQuerySlots * kQueriesPerSlot, &m_queries[0][0]);
    glCreateBuffers(1, &m_clusterCounts);
    glNamedBufferStorage(m_clusterCounts, kClusterCount * sizeof(uint32_t), nullptr, 0);
    glCreateBuffers(1, &m_clusterLights);
    glNamedBufferStorage(m_clusterLights, size_t(kClusterCount) * kMaxLightsPerCluster * sizeof(uint32_t), nullptr, 0);

    // SSAO kernel: points in the +Z hemisphere, packed closer to the origin.
    uint32_t seed = 12345u;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
    for (int i = 0; i < 16; ++i) {
        glm::vec3 v(rnd() * 2.0f - 1.0f, rnd() * 2.0f - 1.0f, rnd());
        v = glm::normalize(v) * rnd();
        float scale = float(i) / 16.0f;
        m_ssaoKernel[i] = v * glm::mix(0.1f, 1.0f, scale * scale);
    }
}

static void deleteTargets(std::initializer_list<unsigned*> fbos, std::initializer_list<unsigned*> textures) {
    for (unsigned* f : fbos) { glDeleteFramebuffers(1, f); *f = 0; }
    for (unsigned* t : textures) { glDeleteTextures(1, t); *t = 0; }
}

VoxelRenderer::~VoxelRenderer() {
    glDeleteVertexArrays(1, &m_cubeVao);
    glDeleteVertexArrays(1, &m_emptyVao);
    glDeleteBuffers(1, &m_cubeVbo);
    glDeleteBuffers(1, &m_cubeEbo);
    glDeleteBuffers(1, &m_lightBuffer);
    glDeleteBuffers(1, &m_particleBuffer);
    glDeleteBuffers(1, &m_clusterCounts);
    glDeleteTextures(1, &m_tileMask);
    glDeleteBuffers(1, &m_fragCounterBuffer);
    glDeleteTextures(1, &m_softDepth);
    glDeleteFramebuffers(1, &m_coarseFbo);
    glDeleteTextures(1, &m_coarseTex);
    glDeleteBuffers(1, &m_clusterLights);
    glDeleteQueries(kQuerySlots * kQueriesPerSlot, &m_queries[0][0]);
    deleteTargets({&m_aoHistFbo[0], &m_aoHistFbo[1]}, {&m_aoHist[0], &m_aoHist[1]});
    GpuVolume::collectRetired(0.0f, true);
    deleteTargets({&m_shadowFbo, &m_sceneFbo, &m_aoFbo, &m_aoBlurFbo, &m_pointShadowFbo, &m_glassFbo},
                  {&m_shadowDepth, &m_shadowTint, &m_shadowCacheDepth, &m_shadowCacheTint, &m_direct, &m_ambient, &m_normal, &m_depth, &m_ao, &m_aoBlur,
                   &m_pointShadowDepth, &m_pointShadowTint, &m_glassRadiance, &m_glassTransmittance, &m_glassRefract, &m_glassDepth});
}

// --- GPU timers ------------------------------------------------------------------
// Each pass is wrapped in a GL_TIME_ELAPSED query (they can't nest, so passes are timed one after
// another), and the whole frame between two GL_TIMESTAMP queries. Queries written in frame N are
// read in frame N + kQuerySlots, by which time the GPU has long finished them; a result that still
// isn't available is skipped rather than waited for.
void VoxelRenderer::beginTimer(int timer) {
    if (!m_timersOn) return;
    glBeginQuery(GL_TIME_ELAPSED, m_queries[m_querySlot][timer]);
    m_queryUsed[m_querySlot][timer] = true;
}

void VoxelRenderer::endTimer() {
    if (m_timersOn) glEndQuery(GL_TIME_ELAPSED);
}

void VoxelRenderer::collectTimers() {
    const int slot = m_querySlot; // the oldest slot, about to be reused
    bool any = false;
    auto ready = [&](int q) {
        GLint avail = 0;
        glGetQueryObjectiv(m_queries[slot][q], GL_QUERY_RESULT_AVAILABLE, &avail);
        return avail != 0;
    };
    for (int t = 0; t < kTimerCount; ++t) {
        if (!m_queryUsed[slot][t]) { m_gpuMs[t] = 0.0f; continue; }
        if (!ready(t)) continue;
        GLuint64 ns = 0;
        glGetQueryObjectui64v(m_queries[slot][t], GL_QUERY_RESULT, &ns);
        m_gpuMs[t] = float(double(ns) * 1e-6);
        any = true;
    }
    const int q0 = kTimerCount, q1 = kTimerCount + 1;
    if (m_queryUsed[slot][q0] && m_queryUsed[slot][q1] && ready(q1)) {
        GLuint64 a = 0, b = 0;
        glGetQueryObjectui64v(m_queries[slot][q0], GL_QUERY_RESULT, &a);
        glGetQueryObjectui64v(m_queries[slot][q1], GL_QUERY_RESULT, &b);
        m_gpuTotalMs = float(double(b - a) * 1e-6);
        any = true;
    }
    if (any) m_gpuValid = true;
    for (bool& u : m_queryUsed[slot]) u = false;
}

void VoxelRenderer::reloadShaders() {
    for (Shader* s : {&m_shader, &m_shadowShader, &m_skyShader, &m_groundShader, &m_ssaoShader, &m_blurShader,
                      &m_compositeShader, &m_pointShadowShader, &m_clusterShader, &m_glassShader, &m_frontShader, &m_shadowFrontShader, &m_countShader, &m_coarseShader, &m_ssaoTemporalShader, &m_particleShader})
        s->reload();
    invalidatePointShadows();
    invalidateShadowCache();
}

void VoxelRenderer::ensureShadowMap(int size) {
    if (size == m_shadowSize) return;
    deleteTargets({&m_shadowFbo}, {&m_shadowDepth, &m_shadowTint, &m_shadowCacheDepth, &m_shadowCacheTint});
    m_shadowSize = size;
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &m_shadowDepth);
    glTextureStorage3D(m_shadowDepth, 1, GL_DEPTH_COMPONENT32F, size, size, kCascades);
    glTextureParameteri(m_shadowDepth, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(m_shadowDepth, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(m_shadowDepth, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_shadowDepth, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_shadowDepth, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTextureParameteri(m_shadowDepth, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &m_shadowTint);
    glTextureStorage3D(m_shadowTint, 1, GL_RGBA8, size, size, kCascades);
    glTextureParameteri(m_shadowTint, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(m_shadowTint, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(m_shadowTint, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_shadowTint, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCreateFramebuffers(1, &m_shadowFbo);
    glNamedFramebufferDrawBuffer(m_shadowFbo, GL_COLOR_ATTACHMENT0);
    glNamedFramebufferReadBuffer(m_shadowFbo, GL_NONE);
    // Until shadows are rendered the tint must read as "no glass".
    const float white[4] = {1, 1, 1, 1};
    glClearTexImage(m_shadowTint, 0, GL_RGBA, GL_FLOAT, white);
    // Static-caster cache (same formats, so glCopyImageSubData can copy layers across).
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &m_shadowCacheDepth);
    glTextureStorage3D(m_shadowCacheDepth, 1, GL_DEPTH_COMPONENT32F, size, size, kCascades);
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &m_shadowCacheTint);
    glTextureStorage3D(m_shadowCacheTint, 1, GL_RGBA8, size, size, kCascades);
    invalidateShadowCache();
}

void VoxelRenderer::ensurePointShadows(int size) {
    if (size == m_pointShadowSize) return;
    invalidatePointShadows();
    deleteTargets({&m_pointShadowFbo}, {&m_pointShadowDepth, &m_pointShadowTint});
    m_pointShadowSize = size;
    glCreateTextures(GL_TEXTURE_CUBE_MAP_ARRAY, 1, &m_pointShadowDepth);
    glTextureStorage3D(m_pointShadowDepth, 1, GL_DEPTH_COMPONENT32F, size, size, 6 * kMaxShadowedLights);
    glTextureParameteri(m_pointShadowDepth, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(m_pointShadowDepth, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(m_pointShadowDepth, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTextureParameteri(m_pointShadowDepth, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glCreateTextures(GL_TEXTURE_CUBE_MAP_ARRAY, 1, &m_pointShadowTint);
    glTextureStorage3D(m_pointShadowTint, 1, GL_RGBA8, size, size, 6 * kMaxShadowedLights);
    glTextureParameteri(m_pointShadowTint, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(m_pointShadowTint, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glCreateFramebuffers(1, &m_pointShadowFbo);
    glNamedFramebufferDrawBuffer(m_pointShadowFbo, GL_COLOR_ATTACHMENT0);
    glNamedFramebufferReadBuffer(m_pointShadowFbo, GL_NONE);
}

namespace {
bool anyLightMaterial(const Palette& pal) {
    for (int i = 1; i < 256; ++i)
        if (pal.materials[size_t(i)] == Material::Light) return true;
    return false;
}

// The emissive cluster of one chunk (count 0 when it has no light voxels).
GpuVolume::EmissiveCluster scanEmissive(const VoxelObject& obj, int chunk, bool anyLight) {
    GpuVolume::EmissiveCluster c;
    if (!anyLight) return c;
    const auto& pal = obj.palette();
    const glm::ivec3 lo = obj.chunkMin(chunk), hi = obj.chunkMax(chunk);
    glm::vec3 bmin(1e9f), bmax(-1e9f), open(0.0f);
    for (int z = lo.z; z < hi.z; ++z)
        for (int y = lo.y; y < hi.y; ++y)
            for (int x = lo.x; x < hi.x; ++x) {
                uint8_t v = obj.get({x, y, z});
                if (!v || pal.materials[v] != Material::Light) continue;
                glm::vec3 p = glm::vec3(x, y, z) + 0.5f;
                c.center += p;
                c.color += glm::pow(glm::vec3(pal.colors[v]) / 255.0f, glm::vec3(2.2f));
                c.count += 1.0f;
                bmin = glm::min(bmin, p);
                bmax = glm::max(bmax, p);
                // Which way does this light voxel face? Sum directions toward empty neighbours.
                static const glm::ivec3 kDirs[6] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
                for (const glm::ivec3& d : kDirs)
                    if (!obj.get(glm::ivec3(x, y, z) + d)) open += glm::vec3(d);
            }
    if (c.count > 0.0f) {
        c.center /= c.count;
        c.color /= c.count;
        c.extent = glm::length(bmax - bmin) * 0.5f + 0.5f;
        // A lamp flush with a wall would light the wall at a grazing angle only. Move the light
        // one voxel out of the surface it faces, like a real bulb sitting in front of its socket.
        if (glm::dot(open, open) > 1e-4f) c.center += glm::normalize(open);
    }
    return c;
}

// Occupancy bits per palette index: 1 = voxel, 3 = opaque voxel.
std::array<uint8_t, 256> occupancyBits(const Palette& pal) {
    std::array<uint8_t, 256> bits;
    bits[0] = 0;
    for (size_t i = 1; i < 256; ++i) bits[i] = pal.materials[i] == Material::Glass || pal.materials[i] == Material::Water ? 1 : 3;
    return bits;
}

// Bits 0-1 of every occupancy level over one 16^3 chunk (= 4^3 texels of level 0, 2^3 of level 1,
// 1 of level 2). Bit 2 is cleared (see dilateNearOpaque).
void buildOccupancyChunk(const VoxelObject& obj, std::vector<uint8_t>* occ, glm::ivec3 occDims,
                         const std::array<uint8_t, 256>& bits, int chunk) {
    const glm::ivec3 d = obj.dims();
    const uint8_t* vox = obj.data().data();
    const glm::ivec3 od[3] = {occDims, occDims >> 1, occDims >> 2};
    auto at = [&](int l, glm::ivec3 c) -> uint8_t& { return occ[l][size_t(c.x + od[l].x * (c.y + od[l].y * c.z))]; };
    const glm::ivec3 lo = obj.chunkMin(chunk), hi = obj.chunkMax(chunk);
    const glm::ivec3 b0 = lo / 4;
    uint8_t l0[4][4][4] = {};
    for (int z = lo.z; z < hi.z; ++z)
        for (int y = lo.y; y < hi.y; ++y) {
            const uint8_t* row = vox + size_t(d.x) * (size_t(y) + size_t(d.y) * z);
            uint8_t* dst = l0[(z - lo.z) >> 2][(y - lo.y) >> 2];
            for (int x = lo.x; x < hi.x; ++x) dst[(x - lo.x) >> 2] |= bits[row[x]];
        }
    uint8_t l1[2][2][2] = {};
    uint8_t l2 = 0;
    for (int z = 0; z < 4; ++z)
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                const uint8_t v = l0[z][y][x];
                at(0, b0 + glm::ivec3(x, y, z)) = v;
                l1[z >> 1][y >> 1][x >> 1] |= v;
                l2 |= v;
            }
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x) at(1, b0 / 2 + glm::ivec3(x, y, z)) = l1[z][y][x];
    at(2, b0 / 4) = l2;
}
} // namespace

void VoxelRenderer::prepare(VoxelObject& obj) {
    auto p = std::make_unique<PreparedVolume>();
    p->contentVersion = obj.contentVersion();
    p->occDims = GpuVolume::occDimsFor(obj.dims());
    for (int l = 0; l < GpuVolume::kOccLevels; ++l) {
        const glm::ivec3 ld = p->occDims >> l;
        p->occ[l].assign(size_t(ld.x) * ld.y * ld.z, 0);
    }
    const auto bits = occupancyBits(obj.palette());
    for (int c = 0; c < obj.chunkCount(); ++c) buildOccupancyChunk(obj, p->occ, p->occDims, bits, c);
    p->emissive.assign(size_t(obj.chunkCount()), {});
    const bool anyLight = anyLightMaterial(obj.palette());
    if (anyLight)
        for (int c = 0; c < obj.chunkCount(); ++c) {
            p->emissive[size_t(c)] = scanEmissive(obj, c, true);
            if (p->emissive[size_t(c)].count > 0.0f) ++p->emissiveCount;
        }
    obj.m_prepared = std::move(p);
}

void VoxelRenderer::updateEmissive(VoxelObject& obj, bool all) {
    GpuVolume& gpu = *obj.m_gpu;
    if (int(gpu.emissive.size()) != obj.chunkCount()) {
        gpu.emissive.assign(size_t(obj.chunkCount()), {});
        all = true;
    }
    const bool anyLight = anyLightMaterial(obj.palette());
    auto scan = [&](int chunk) {
        const GpuVolume::EmissiveCluster c = scanEmissive(obj, chunk, anyLight);
        GpuVolume::EmissiveCluster& slot = gpu.emissive[size_t(chunk)];
        gpu.emissiveCount += (c.count > 0.0f ? 1 : 0) - (slot.count > 0.0f ? 1 : 0);
        slot = c;
    };
    if (all) {
        gpu.emissiveCount = 0;
        for (auto& e : gpu.emissive) e = {};
        if (anyLight)
            for (int c = 0; c < obj.chunkCount(); ++c) scan(c);
    } else {
        for (int c : obj.renderDirtyChunks()) scan(c);
    }
}

void VoxelRenderer::gatherLights(std::span<const std::unique_ptr<VoxelObject>> objects, std::span<const PointLight> lights,
                                 const Camera& camera, float aspect, const VoxelRenderSettings& s, float alpha) {
    struct Candidate { GpuLight gpu; bool shadows; float score; };
    std::vector<Candidate> cands;
    const float reach = s.shadowDistance;
    auto consider = [&](glm::vec3 pos, glm::vec3 color, float intensity, float range, bool shadows, float minDist) {
        float d = glm::length(pos - camera.position);
        if (d > reach + range || intensity <= 0.0f) return;
        Candidate c;
        c.gpu.posRange = glm::vec4(pos, range);
        c.gpu.colorIntensity = glm::vec4(color, intensity);
        c.gpu.params = glm::vec4(-1.0f, minDist, 0.0f, 0.0f);
        c.gpu.pad = glm::vec4(0.0f);
        c.shadows = shadows;
        c.score = intensity / (1.0f + std::max(d - range, 0.0f) * std::max(d - range, 0.0f) * 0.05f);
        cands.push_back(c);
    };
    if (s.pointLights)
        for (const PointLight& l : lights) consider(l.position, l.color, l.intensity, l.range, l.castShadows, 0.0f);
    if (s.emissiveLights)
        for (const auto& o : objects) {
            if (!o->m_gpu || o->m_gpu->emissiveCount == 0) continue;
            const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
            for (const auto& e : o->m_gpu->emissive) {
                if (e.count <= 0.0f) continue;
                float intensity = s.emissiveIntensity * std::pow(e.count, 0.75f);
                float range = glm::clamp(3.0f * std::sqrt(intensity), 3.0f, 30.0f);
                consider(glm::vec3(model * glm::vec4(e.center, 1.0f)), e.color, intensity, range, true,
                         e.extent * o->voxelSize());
            }
        }

    std::sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
    if (cands.size() > size_t(kMaxLights)) cands.resize(size_t(kMaxLights));

    int slot = 0;
    const int maxShadowed = s.pointShadows ? std::min(s.maxShadowedLights, int(kMaxShadowedLights)) : 0;
    // Shadow slots only go to lights that can light something on screen: a light whose sphere is
    // outside the view frustum lights nothing visible, and far lights aren't worth a cube map.
    const auto camPlanes = frustumPlanes(camera.projection(aspect) * camera.view(), true);
    auto shadowWorthy = [&](const GpuLight& g) {
        const glm::vec3 pos(g.posRange);
        const float range = g.posRange.w;
        return glm::length(pos - camera.position) - range < s.pointShadowDistance && sphereVisible(camPlanes, pos, range);
    };
    m_frameLights.clear();
    for (auto& c : cands) {
        if (c.shadows && slot < maxShadowed && shadowWorthy(c.gpu)) c.gpu.params.x = float(slot++);
        m_frameLights.push_back(c.gpu);
    }
    if (!m_frameLights.empty())
        glNamedBufferSubData(m_lightBuffer, 0, GLsizeiptr(m_frameLights.size() * sizeof(GpuLight)), m_frameLights.data());
    m_stats.lights = int(m_frameLights.size());
    m_stats.shadowedLights = slot;
}

// --- Shadow pass helpers -------------------------------------------------------
// Every shadow map layer is drawn in two passes. Pass 0 writes the depth of the first opaque
// voxel (glass is see-through for it). Pass 1 draws only objects with glass: it depth-tests
// against pass 0 without writing depth, and multiplies the light color that made it through the
// glass into the tint target, which was cleared to white.
namespace {
// Glass or water: see-through voxels, drawn by the glass pass.
bool hasGlass(const VoxelObject& o) {
    if (!o.mayHaveGlass) return false;
    for (size_t i = 1; i < 256; ++i)
        if (o.palette().materials[i] == Material::Glass || o.palette().materials[i] == Material::Water) return true;
    return false;
}
// Objects drawn in the colored-shadow pass: those with glass. Terrain water is left out: it would
// put most of the terrain through the pass again for a barely visible tint on the bottom.
bool castsTint(const VoxelObject& o) { return o.terrainRole == VoxelObject::TerrainRole::None && hasGlass(o); }
void bindVolume(const GpuVolume& g) {
    glBindTextureUnit(0, g.voxelTexture);
    glBindTextureUnit(1, g.paletteTexture);
    glBindTextureUnit(3, g.materialTexture);
    glBindTextureUnit(16, g.occupancyTexture);
}
void beginShadowLayer() {
    const float white[4] = {1, 1, 1, 1};
    const float one = 1.0f;
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearBufferfv(GL_COLOR, 0, white);
    glClearBufferfv(GL_DEPTH, 0, &one);
}
void setShadowPass(Shader& s, int pass) {
    s.set("uTintPass", pass);
    if (pass == 0) {
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    } else {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_DST_COLOR, GL_ZERO); // multiply
    }
}
void endShadowLayer() {
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}
} // namespace

void VoxelRenderer::renderPointShadows(std::span<const std::unique_ptr<VoxelObject>> objects, float alpha) {
    if (m_stats.shadowedLights == 0 || !m_pointShadowShader.valid()) return;
    static const glm::vec3 kDirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    static const glm::vec3 kUps[6] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};

    if (m_glassTint != m_pointShadowGlassTint || m_skipEmpty != m_pointShadowSkipEmpty) {
        invalidatePointShadows();
        m_pointShadowGlassTint = m_glassTint;
        m_pointShadowSkipEmpty = m_skipEmpty;
    }

    // World bounds of every object once.
    struct Item { const VoxelObject* o; glm::mat4 model; glm::vec3 center; float radius; };
    std::vector<Item> items;
    items.reserve(objects.size());
    for (const auto& o : objects) {
        if (o->solidCount() == 0 || !o->m_gpu) continue;
        const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
        items.push_back({o.get(), model, glm::vec3(model * glm::vec4(glm::vec3(o->dims()) * 0.5f, 1.0f)),
                         glm::length(o->worldSize()) * 0.5f});
    }

    bool bound = false;
    std::vector<const Item*> nearby, inFace;
    for (const GpuLight& l : m_frameLights) {
        int slot = int(l.params.x);
        if (slot < 0) continue;
        const glm::vec3 pos(l.posRange);
        const float range = l.posRange.w;
        PointShadowCache& cache = m_pointShadowCache[slot];

        // Objects this light can reach.
        nearby.clear();
        for (const Item& it : items)
            if (glm::length(it.center - pos) < range + it.radius) nearby.push_back(&it);

        const glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f, 0.05f, range);
        for (int face = 0; face < 6; ++face) {
            const glm::mat4 viewProj = proj * glm::lookAt(pos, pos + kDirs[face], kUps[face]);
            const auto planes = frustumPlanes(viewProj, false);
            // What this face sees, and a hash of it: re-render only when that changed.
            inFace.clear();
            uint64_t h = 1469598103934665603ull;
            hashValue(h, l.posRange);
            hashValue(h, l.params.y);
            for (const Item* it : nearby) {
                if (!sphereVisible(planes, it->center, it->radius)) continue;
                inFace.push_back(it);
                hashValue(h, it->o->m_gpu->id);
                hashValue(h, it->o->m_gpu->version);
                // A resting object's interpolated matrix still wobbles in the last bits as alpha
                // changes, so hash its transform instead.
                const VoxelObject& o = *it->o;
                if (o.prevPosition == o.position && o.prevRotation == o.rotation) {
                    hashValue(h, o.position);
                    hashValue(h, o.rotation);
                } else {
                    hashValue(h, it->model);
                }
            }
            if (cache.valid && cache.faceHash[face] == h) continue;
            cache.faceHash[face] = h;
            ++m_stats.pointShadowFacesRendered;

            if (!bound) {
                bound = true;
                glBindFramebuffer(GL_FRAMEBUFFER, m_pointShadowFbo);
                glViewport(0, 0, m_pointShadowSize, m_pointShadowSize);
                glCullFace(GL_FRONT); // back faces, so lights inside an object's box still work
                m_pointShadowShader.bind();
                m_pointShadowShader.set("uVoxels", 0);
                m_pointShadowShader.set("uPalette", 1);
                m_pointShadowShader.set("uMaterials", 3);
                m_pointShadowShader.set("uSkipEmpty", m_skipEmpty ? 1 : 0);
            }
            m_pointShadowShader.set("uLightPos", pos);
            m_pointShadowShader.set("uRange", range);
            m_pointShadowShader.set("uMinDist", l.params.y);
            glNamedFramebufferTextureLayer(m_pointShadowFbo, GL_DEPTH_ATTACHMENT, m_pointShadowDepth, 0, slot * 6 + face);
            glNamedFramebufferTextureLayer(m_pointShadowFbo, GL_COLOR_ATTACHMENT0, m_pointShadowTint, 0, slot * 6 + face);
            m_pointShadowShader.set("uViewProj", viewProj);
            beginShadowLayer();
            for (int pass = 0; pass < 2; ++pass) {
                setShadowPass(m_pointShadowShader, pass);
                for (const Item* it : inFace) {
                    if (pass == 1 && (!m_glassTint || !castsTint(*it->o))) continue;
                    m_pointShadowShader.set("uModel", it->model);
                    m_pointShadowShader.set("uInvModel", glm::inverse(it->model));
                    m_pointShadowShader.set("uDims", glm::vec3(it->o->dims()));
                    m_pointShadowShader.set("uVoxelSize", it->o->voxelSize());
                    m_pointShadowShader.set("uShadowOpaqueOnly", it->o->terrainRole != VoxelObject::TerrainRole::None ? 1 : 0);
                    bindVolume(*it->o->m_gpu);
                    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
                    if (pass == 0) ++m_stats.pointShadowDraws;
                }
            }
            endShadowLayer();
        }
        cache.valid = true;
    }
    if (bound) glCullFace(GL_BACK);
}

void VoxelRenderer::renderGlass(std::span<const std::unique_ptr<VoxelObject>> objects, const glm::mat4& viewProj,
                                const VoxelRenderSettings& s, const Camera& camera, float alpha) {
    glBindFramebuffer(GL_FRAMEBUFFER, m_glassFbo);
    const float zero[4] = {0, 0, 0, 0}, one[4] = {1, 1, 1, 1};
    glClearBufferfv(GL_COLOR, 0, zero);
    glClearBufferfv(GL_COLOR, 1, one);
    glClearBufferfv(GL_COLOR, 2, zero);
    glClearBufferfv(GL_COLOR, 3, zero); // nearest glass depth, reversed Z: 0 = none
    if (!s.seeThroughGlass || !m_glassShader.valid()) return;

    // No depth buffer here: the shader compares its hit against the scene depth itself.
    // Radiance adds up and transmittance multiplies, so overlapping glass needs no sorting.
    // Refraction: where glass objects overlap, the last one drawn wins; one that writes w = 0 (water
    // seen through from the next terrain tile, glass without refraction) leaves it as it was.
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunci(0, GL_ONE, GL_ONE);
    glBlendFunci(1, GL_DST_COLOR, GL_ZERO);
    glBlendFunci(2, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquationi(3, GL_MAX);
    glBindVertexArray(m_cubeVao);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_FRONT); // back faces, one fragment per object and pixel, camera may be inside
    m_glassShader.bind();
    setLightingUniforms(m_glassShader, s, camera);
    m_glassShader.set("uViewProj", viewProj);
    m_glassShader.set("uVoxels", 0);
    m_glassShader.set("uPalette", 1);
    m_glassShader.set("uMaterials", 3);
    m_glassShader.set("uSkipEmpty", s.skipEmpty ? 1 : 0);
    m_glassShader.set("uSceneDepth", 4);
    m_glassShader.set("uInvViewProj", glm::inverse(viewProj));
    m_glassShader.set("uRefraction", s.glassRefraction ? 1 : 0);
    setTerrainFadeUniforms(m_glassShader);
    glBindTextureUnit(4, m_depth);
    glBindTextureUnit(15, m_tileMask);
    const auto planes = frustumPlanes(viewProj, true);
    auto draw = [&](const VoxelObject* o) {
        if (o->solidCount() == 0 || !o->m_gpu || !hasGlass(*o)) return;
        const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
        const glm::vec3 center = glm::vec3(model * glm::vec4(glm::vec3(o->dims()) * 0.5f, 1.0f));
        if (!sphereVisible(planes, center, glm::length(o->worldSize()) * 0.5f)) return;
        if (s.cullHiddenFarTerrain && o->terrainRole == VoxelObject::TerrainRole::Far && farTileHidden(*o, model)) return;
        m_glassShader.set("uModel", model);
        m_glassShader.set("uInvModel", glm::inverse(model));
        m_glassShader.set("uDims", glm::vec3(o->dims()));
        m_glassShader.set("uVoxelSize", o->voxelSize());
        m_glassShader.set("uTerrainRole", int(o->terrainRole));
        m_glassShader.set("uGlassTop", o->glassTop >= 0 ? float(o->glassTop) : -1.0f);
        bindVolume(*o->m_gpu);
        glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
    };
    for (const auto& o : objects) draw(o.get());
    // Far terrain tiles aren't in the scene: their water is drawn here too.
    if (m_terrain)
        for (const VoxelObject* o : m_terrain->lodObjects()) draw(o);
    glCullFace(GL_BACK);
    glBlendEquationi(3, GL_FUNC_ADD);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
}

void VoxelRenderer::setTerrainFadeUniforms(Shader& s) const {
    s.set("uTileMask", 15);
    s.set("uMaskOrigin", m_maskOrigin);
    s.set("uMaskSize", kTileMaskSize);
    if (m_terrain) {
        s.set("uTileSize", m_terrain->tileSize());
        s.set("uFadeFocus", m_terrain->fadeFocus());
        s.set("uFadeAlt", m_terrain->fadeAltitude());
        s.set("uFadeRange", m_terrain->fadeRange());
    } else {
        s.set("uFadeRange", glm::vec2(1e9f, 2e9f));
    }
}

void VoxelRenderer::updateTileMask(const Camera& camera) {
    // Mask of loaded near terrain tiles around the camera: far tiles hide where these are fully
    // shown. One texel per tile.
    if (!m_terrain) return;
    const float ts = m_terrain->tileSize();
    m_maskOrigin = glm::ivec2(glm::floor(glm::vec2(camera.position.x, camera.position.z) / ts)) - kTileMaskSize / 2;
    std::vector<uint8_t> mask(size_t(kTileMaskSize) * kTileMaskSize, 0);
    for (glm::ivec2 t : m_terrain->loadedTiles()) {
        const VoxelObject* o = m_terrain->tileObject(t);
        if (!o || !o->m_gpu) continue; // not uploaded yet (uploadBudgetMs): the far tile under it stays
        glm::ivec2 m = t - m_maskOrigin;
        if (m.x >= 0 && m.y >= 0 && m.x < kTileMaskSize && m.y < kTileMaskSize) mask[size_t(m.y) * kTileMaskSize + m.x] = 255;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(m_tileMask, 0, 0, 0, kTileMaskSize, kTileMaskSize, GL_RED, GL_UNSIGNED_BYTE, mask.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

// True when nothing of far tile o can show in the main pass: every hit in it would be discarded by
// hiddenUnderNearTerrain (surface.glsl). Its whole footprint is inside fadeRange.x of the focus
// (the farthest corner decides) and over near tiles that are in the tile mask, loaded, uploaded and
// not empty (an empty or missing tile would leave a hole the far tile has to fill).
bool VoxelRenderer::farTileHidden(const VoxelObject& o, const glm::mat4& model) const {
    if (!m_terrain) return false;
    glm::vec2 mn(1e30f), mx(-1e30f);
    const glm::vec3 d(o.dims());
    for (int i = 0; i < 8; ++i) {
        const glm::vec4 c = model * glm::vec4(d * glm::vec3(i & 1, (i >> 1) & 1, (i >> 2) & 1), 1.0f);
        mn = glm::min(mn, glm::vec2(c.x, c.z));
        mx = glm::max(mx, glm::vec2(c.x, c.z));
    }
    const glm::vec2 focus = m_terrain->fadeFocus();
    const float alt = m_terrain->fadeAltitude();
    const float reach = m_terrain->fadeRange().x - 0.01f; // a centimeter of slack against rounding
    const glm::vec2 farthest = glm::max(glm::abs(mn - focus), glm::abs(mx - focus));
    if (reach <= 0.0f || glm::dot(farthest, farthest) + alt * alt >= reach * reach) return false;
    const float ts = m_terrain->tileSize();
    const glm::ivec2 lo(glm::floor(mn / ts)), hi(glm::floor(mx / ts));
    for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x) {
            const glm::ivec2 m = glm::ivec2(x, y) - m_maskOrigin;
            if (m.x < 0 || m.y < 0 || m.x >= kTileMaskSize || m.y >= kTileMaskSize) return false;
            const VoxelObject* n = m_terrain->tileObject({x, y});
            if (!n || n->solidCount() == 0 || !n->m_gpu) return false;
        }
    return true;
}

void VoxelRenderer::buildLightClusters(const Camera& camera, float aspect, const VoxelRenderSettings& s) {
    m_clusterView = camera.view();
    const float tanY = std::tan(camera.fovY * 0.5f);
    m_clusterTan = {tanY * aspect, tanY};
    // Slices are spread between the near plane and the distance lights are kept to; anything
    // farther falls in the last slice.
    m_clusterDepth = {std::max(camera.nearPlane, 0.1f), std::max(s.shadowDistance, 20.0f)};
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_lightBuffer);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m_clusterCounts);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, m_clusterLights);
    if (!s.clusteredLights || !m_clusterShader.valid()) return;
    m_clusterShader.bind();
    m_clusterShader.set("uLightCount", int(m_frameLights.size()));
    m_clusterShader.set("uClusterView", m_clusterView);
    m_clusterShader.set("uClusterTan", m_clusterTan);
    m_clusterShader.set("uClusterDepth", m_clusterDepth);
    glDispatchCompute(1, 1, 24);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
}

void VoxelRenderer::ensureSceneTargets(int w, int h) {
    if (w == m_width && h == m_height && m_sceneFbo) return;
    deleteTargets({&m_sceneFbo, &m_aoFbo, &m_aoBlurFbo, &m_glassFbo},
                  {&m_direct, &m_ambient, &m_normal, &m_depth, &m_ao, &m_aoBlur, &m_glassRadiance, &m_glassTransmittance,
                   &m_glassRefract, &m_glassDepth});
    m_width = w;
    m_height = h;
    auto makeTex = [&](unsigned& tex, GLenum format, GLenum filter) {
        glCreateTextures(GL_TEXTURE_2D, 1, &tex);
        glTextureStorage2D(tex, 1, format, w, h);
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    makeTex(m_direct, GL_RGBA16F, GL_NEAREST);
    makeTex(m_ambient, GL_RGBA16F, GL_NEAREST);
    makeTex(m_normal, GL_RGB10_A2, GL_NEAREST);
    makeTex(m_depth, GL_DEPTH_COMPONENT32F, GL_NEAREST);
    makeTex(m_glassRadiance, GL_RGBA16F, GL_NEAREST);
    makeTex(m_glassTransmittance, GL_RGBA8, GL_NEAREST);
    makeTex(m_glassRefract, GL_RGBA32F, GL_NEAREST);
    makeTex(m_glassDepth, GL_R32F, GL_NEAREST);

    glCreateFramebuffers(1, &m_sceneFbo);
    glNamedFramebufferTexture(m_sceneFbo, GL_COLOR_ATTACHMENT0, m_direct, 0);
    glNamedFramebufferTexture(m_sceneFbo, GL_COLOR_ATTACHMENT1, m_ambient, 0);
    glNamedFramebufferTexture(m_sceneFbo, GL_COLOR_ATTACHMENT2, m_normal, 0);
    glNamedFramebufferTexture(m_sceneFbo, GL_DEPTH_ATTACHMENT, m_depth, 0);
    const GLenum bufs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    glNamedFramebufferDrawBuffers(m_sceneFbo, 3, bufs);

    glCreateFramebuffers(1, &m_glassFbo);
    glNamedFramebufferTexture(m_glassFbo, GL_COLOR_ATTACHMENT0, m_glassRadiance, 0);
    glNamedFramebufferTexture(m_glassFbo, GL_COLOR_ATTACHMENT1, m_glassTransmittance, 0);
    glNamedFramebufferTexture(m_glassFbo, GL_COLOR_ATTACHMENT2, m_glassRefract, 0);
    glNamedFramebufferTexture(m_glassFbo, GL_COLOR_ATTACHMENT3, m_glassDepth, 0);
    const GLenum glassBufs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    glNamedFramebufferDrawBuffers(m_glassFbo, 4, glassBufs);

    m_aoScale = 0; // AO targets follow (ensureAoTargets)

    if (glCheckNamedFramebufferStatus(m_sceneFbo, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        log::error("Scene framebuffer incomplete");
}

void VoxelRenderer::ensureAoTargets(int scale) {
    const glm::ivec2 size((m_width + scale - 1) / scale, (m_height + scale - 1) / scale);
    if (scale == m_aoScale && size == m_aoSize && m_aoFbo) return;
    deleteTargets({&m_aoFbo, &m_aoBlurFbo, &m_aoHistFbo[0], &m_aoHistFbo[1]}, {&m_ao, &m_aoBlur, &m_aoHist[0], &m_aoHist[1]});
    m_aoScale = scale;
    m_aoSize = size;
    m_aoHistValid = false;
    auto make = [&](unsigned& tex, unsigned& fbo, GLenum format, GLenum filter) {
        glCreateTextures(GL_TEXTURE_2D, 1, &tex);
        glTextureStorage2D(tex, 1, format, size.x, size.y);
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glCreateFramebuffers(1, &fbo);
        glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, tex, 0);
    };
    make(m_ao, m_aoFbo, GL_R8, GL_LINEAR);
    make(m_aoBlur, m_aoBlurFbo, GL_R8, GL_LINEAR);
    for (int i = 0; i < 2; ++i) make(m_aoHist[i], m_aoHistFbo[i], GL_RGBA16F, GL_NEAREST);
}

namespace {
// The four wave trains of VoxelRenderSettings::Waves: direction * wavenumber, and phase now.
struct WaveTrains { glm::vec2 k[4]; glm::vec4 phase; };
WaveTrains waveTrains(const VoxelRenderSettings::Waves& w) {
    const float lenScale[4] = {1.0f, 0.61f, 0.37f, 0.23f};
    const float angle[4] = {0.0f, 0.55f, -0.8f, 1.6f};
    const float phase0[4] = {0.0f, 1.7f, 4.1f, 2.6f};
    const glm::vec2 dir = glm::length(w.direction) > 1e-4f ? glm::normalize(w.direction) : glm::vec2(1, 0);
    const float len = std::max(w.wavelength, 0.5f);
    WaveTrains t;
    for (int i = 0; i < 4; ++i) {
        const float c = std::cos(angle[i]), s = std::sin(angle[i]);
        const glm::vec2 d(c * dir.x - s * dir.y, s * dir.x + c * dir.y);
        const float k = 6.2831853f / (len * lenScale[i]);
        const float omega = std::sqrt(9.81f * k) * w.speed; // deep water
        t.k[i] = d * k;
        // Kept small: sin() loses precision on big arguments over a long session.
        t.phase[i] = std::fmod(omega * w.time - phase0[i], 6.2831853f);
    }
    return t;
}
} // namespace

float waveHeight(const VoxelRenderSettings::Waves& w, glm::vec2 p) {
    // Mirrors waveHeight() in lighting.glsl.
    const WaveTrains t = waveTrains(w);
    const float amp[4] = {1.0f, 0.6f, 0.38f, 0.22f};
    float h = 0.0f;
    for (int i = 0; i < 4; ++i) h += amp[i] / 2.2f * std::sin(glm::dot(t.k[i], p) - t.phase[i]);
    return 1.0f - 2.0f * std::pow(0.5f - 0.5f * h, 1.4f);
}

void VoxelRenderer::renderParticles(const VoxelRenderSettings& s, const Camera& camera, const glm::mat4& viewProj) {
    m_stats.particlesDrawn = 0;
    if (!m_particles || m_particles->count() == 0 || !m_particleShader.valid()) return;
    const auto particles = m_particles->particles();
    struct GpuParticle { glm::vec4 posSize, colorEmissive; };
    std::vector<GpuParticle> data;
    data.reserve(particles.size());
    for (const VoxelParticle& p : particles) {
        const float t = std::clamp(p.age / p.life, 0.0f, 1.0f);
        const float size = p.size * (1.0f + (p.endSize - 1.0f) * t);
        if (size <= 0.002f) continue;
        data.push_back({glm::vec4(p.position, size), glm::vec4(p.color, p.emissive)});
    }
    if (data.empty()) return;
    if (data.size() > m_particleCapacity) {
        glDeleteBuffers(1, &m_particleBuffer);
        m_particleCapacity = std::max<size_t>(data.size() * 3 / 2, 4096);
        glCreateBuffers(1, &m_particleBuffer);
        glNamedBufferStorage(m_particleBuffer, m_particleCapacity * sizeof(GpuParticle), nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(m_particleBuffer, 0, data.size() * sizeof(GpuParticle), data.data());
    m_particleShader.bind();
    setLightingUniforms(m_particleShader, s, camera);
    m_particleShader.set("uViewProj", viewProj);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, m_particleBuffer);
    glBindVertexArray(m_emptyVao);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 36, GLsizei(data.size()));
    glBindVertexArray(m_cubeVao);
    m_stats.particlesDrawn = int(data.size());
}

void VoxelRenderer::setLightingUniforms(Shader& s, const VoxelRenderSettings& st, const Camera& camera) {
    s.set("uShadowMap", 2);
    for (int i = 0; i < kCascades; ++i) s.set("uLightViewProj[" + std::to_string(i) + "]", m_lightViewProj[i]);
    s.set("uCascadeSplits", m_cascadeSplits);
    s.set("uCascadeTexelWorld", m_cascadeTexelWorld);
    s.set("uShadowsEnabled", st.shadows ? 1 : 0);
    s.set("uShowCascades", st.showCascades ? 1 : 0);
    s.set("uShadowTexel", glm::vec2(1.0f / float(std::max(m_shadowSize, 1))));
    s.set("uSunDir", glm::normalize(st.sunDirection));
    s.set("uSunColor", st.sunColor);
    s.set("uSkyColor", st.skyColor);
    s.set("uHorizonColor", st.horizonColor);
    s.set("uGroundColor", st.groundBounceColor);
    s.set("uCameraPos", camera.position);
    s.set("uCameraForward", camera.forward());
    s.set("uFogDensity", st.fogDensity);
    s.set("uFogFalloff", st.fogHeightFalloff);
    s.set("uExposure", st.exposure);
    s.set("uLightCount", int(m_frameLights.size()));
    s.set("uPointShadows", 9);
    s.set("uShadowTint", 10);
    s.set("uClusteredLights", st.clusteredLights && m_clusterShader.valid() ? 1 : 0);
    s.set("uClusterView", m_clusterView);
    s.set("uClusterTan", m_clusterTan);
    s.set("uClusterDepth", m_clusterDepth);
    s.set("uPointShadowTint", 11);
    s.set("uPointShadowsEnabled", st.pointShadows ? 1 : 0);
    const glm::vec2 wd = glm::length(st.waves.direction) > 1e-4f ? glm::normalize(st.waves.direction) : glm::vec2(1, 0);
    s.set("uWaves", glm::vec4(st.waves.enabled ? st.waves.amplitude : 0.0f, std::max(st.waves.wavelength, 0.5f),
                              st.waves.speed, st.waves.foam));
    s.set("uWaveDir", wd);
    s.set("uWaveTime", st.waves.time);
    {
        WaveTrains w = waveTrains(st.waves);
        for (int i = 0; i < 4; ++i) s.set("uWaveK[" + std::to_string(i) + "]", w.k[i]);
        s.set("uWavePhase", w.phase);
    }
}

void VoxelRenderer::upload(VoxelObject& obj) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool created = !obj.m_gpu;
    if (created) obj.m_gpu = std::make_unique<GpuVolume>(obj.dims());
    GpuVolume& gpu = *obj.m_gpu;
    ++gpu.version;
    ++(created ? m_stats.uploadsNew : m_stats.uploadsEdited);

    if (obj.voxelsDirty()) {
        const glm::ivec3 d = obj.dims();
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (int(obj.renderDirtyChunks().size()) == obj.chunkCount()) {
            // Everything (a new volume): one upload instead of one per chunk.
            glTextureSubImage3D(gpu.voxelTexture, 0, 0, 0, 0, d.x, d.y, d.z, GL_RED_INTEGER, GL_UNSIGNED_BYTE, obj.data().data());
            m_stats.bytesUploaded += obj.data().size();
        } else {
            // Upload only the dirty chunks, reading them straight out of the full CPU array.
            glPixelStorei(GL_UNPACK_ROW_LENGTH, d.x);
            glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, d.y);
            for (int chunk : obj.renderDirtyChunks()) {
                const glm::ivec3 min = obj.chunkMin(chunk);
                const glm::ivec3 size = obj.chunkMax(chunk) - min;
                glPixelStorei(GL_UNPACK_SKIP_PIXELS, min.x);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, min.y);
                glPixelStorei(GL_UNPACK_SKIP_IMAGES, min.z);
                glTextureSubImage3D(gpu.voxelTexture, 0, min.x, min.y, min.z, size.x, size.y, size.z,
                                    GL_RED_INTEGER, GL_UNSIGNED_BYTE, obj.data().data());
                m_stats.bytesUploaded += size_t(size.x) * size.y * size.z;
            }
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_IMAGES, 0);
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
    if (obj.paletteDirty()) {
        glTextureSubImage2D(gpu.paletteTexture, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE,
                            obj.palette().colors.data());
        // Material parameters per palette entry: roughness, metallic, emissive / 10, glass.
        std::array<glm::u8vec4, 256> params;
        for (size_t i = 0; i < 256; ++i) {
            const Material mat = obj.palette().materials[i];
            const MaterialInfo& m = materialInfo(mat);
            params[i] = glm::u8vec4(glm::round(glm::clamp(glm::vec4(m.roughness, m.metallic, m.emissive / 10.0f,
                                                                     mat == Material::Glass ? 1.0f : mat == Material::Water ? 0.6f : mat == Material::WaterSurface ? 0.15f : 0.0f), 0.0f, 1.0f) * 255.0f));
        }
        glTextureSubImage2D(gpu.materialTexture, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, params.data());
        m_stats.bytesUploaded += 2048;
    }
    const bool paletteChanged = obj.paletteDirty();
    // Occupancy: every chunk when the palette changed (glass flags), else just the edited chunks.
    if (created || paletteChanged || obj.voxelsDirty()) updateOccupancy(obj, created || paletteChanged);
    const PreparedVolume* prep = obj.m_prepared.get();
    if (created && prep && prep->contentVersion == obj.contentVersion() && int(prep->emissive.size()) == obj.chunkCount()) {
        gpu.emissive = std::move(obj.m_prepared->emissive);
        gpu.emissiveCount = prep->emissiveCount;
    } else {
        updateEmissive(obj, paletteChanged || !obj.voxelsDirty());
    }
    obj.m_prepared.reset();
    obj.clearDirty();
    m_stats.uploadMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// Bit 2 of the occupancy (kOccNearOpaque) over texels [lo, hi) of level l: this brick or one of
// its 26 neighbours holds an opaque voxel. The coarse depth pre-pass marches against it: a ray
// passing within one brick of an opaque voxel is sure to meet a marked brick, which is what keeps
// that pass conservative. Reads bit 1 of the neighbours, so their bits 0-1 must be current.
static void dilateNearOpaque(GpuVolume& gpu, int l, glm::ivec3 lo, glm::ivec3 hi) {
    const glm::ivec3 od = gpu.occLevelDims(l);
    std::vector<uint8_t>& occ = gpu.occ[l];
    auto at = [&](int x, int y, int z) -> uint8_t& { return occ[size_t(x + od.x * (y + od.y * z))]; };
    lo = glm::max(lo, glm::ivec3(0));
    hi = glm::min(hi, od);
    for (int z = lo.z; z < hi.z; ++z)
        for (int y = lo.y; y < hi.y; ++y)
            for (int x = lo.x; x < hi.x; ++x) {
                uint8_t close = 0;
                for (int dz = std::max(z - 1, 0); dz <= std::min(z + 1, od.z - 1) && !close; ++dz)
                    for (int dy = std::max(y - 1, 0); dy <= std::min(y + 1, od.y - 1); ++dy)
                        for (int dx = std::max(x - 1, 0); dx <= std::min(x + 1, od.x - 1); ++dx)
                            close |= at(dx, dy, dz) & 2;
                uint8_t& v = at(x, y, z);
                v = uint8_t((v & ~4) | (close ? 4 : 0));
            }
}

// Fills in bit 2 everywhere for a volume built while the coarse pre-pass was off.
void VoxelRenderer::ensureNearOpaque(GpuVolume& gpu) {
    if (gpu.nearOpaqueValid) return;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int l = 0; l < GpuVolume::kOccLevels; ++l) {
        const glm::ivec3 od = gpu.occLevelDims(l);
        dilateNearOpaque(gpu, l, glm::ivec3(0), od);
        glTextureSubImage3D(gpu.occupancyTexture, l, 0, 0, 0, od.x, od.y, od.z, GL_RED_INTEGER, GL_UNSIGNED_BYTE,
                            gpu.occ[l].data());
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    m_stats.bytesUploaded += gpu.occupancyBytes();
    gpu.nearOpaqueValid = true;
}

void VoxelRenderer::updateOccupancy(VoxelObject& obj, bool all) {
    const auto t0 = std::chrono::steady_clock::now();
    GpuVolume& gpu = *obj.m_gpu;
    const glm::ivec3 od[3] = {gpu.occLevelDims(0), gpu.occLevelDims(1), gpu.occLevelDims(2)};
    const std::vector<int>& dirty = obj.renderDirtyChunks();
    const int count = all ? obj.chunkCount() : int(dirty.size());
    PreparedVolume* prep = obj.m_prepared.get();
    if (all && prep && prep->contentVersion == obj.contentVersion() && prep->occDims == gpu.occDims) {
        for (int l = 0; l < GpuVolume::kOccLevels; ++l) gpu.occ[l] = std::move(prep->occ[l]); // built off this thread
        ++m_stats.uploadsPrepared;
    } else {
        const auto bits = occupancyBits(obj.palette());
        for (int i = 0; i < count; ++i) buildOccupancyChunk(obj, gpu.occ, gpu.occDims, bits, all ? i : dirty[size_t(i)]);
    }

    // Bit 2 for the coarse depth pre-pass, only while it is on (see dilateNearOpaque).
    auto chunkRange = [&](int l, int c, glm::ivec3& lo, glm::ivec3& hi) {
        const glm::ivec3 m = obj.chunkMin(c) / (4 << l);
        lo = glm::max(m - 1, glm::ivec3(0));
        hi = glm::min(m + (4 >> l) + 1, od[l]);
    };
    if (m_nearOpaqueBits && (all || gpu.nearOpaqueValid)) {
        for (int l = 0; l < GpuVolume::kOccLevels; ++l) {
            if (all) { dilateNearOpaque(gpu, l, glm::ivec3(0), od[l]); continue; }
            for (int c : dirty) {
                glm::ivec3 lo, hi;
                chunkRange(l, c, lo, hi);
                dilateNearOpaque(gpu, l, lo, hi);
            }
        }
        gpu.nearOpaqueValid = true;
    } else {
        gpu.nearOpaqueValid = false;
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (all || count * 8 > obj.chunkCount()) {
        // Many chunks: upload whole levels (they are small: 1/64 of the voxels and less).
        for (int l = 0; l < GpuVolume::kOccLevels; ++l)
            glTextureSubImage3D(gpu.occupancyTexture, l, 0, 0, 0, od[l].x, od[l].y, od[l].z, GL_RED_INTEGER,
                                GL_UNSIGNED_BYTE, gpu.occ[l].data());
        m_stats.bytesUploaded += gpu.occupancyBytes();
    } else {
        for (int l = 0; l < GpuVolume::kOccLevels; ++l) {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, od[l].x);
            glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, od[l].y);
            for (int c : dirty) {
                glm::ivec3 lo, hi; // the chunk's texels plus a border (bit 2 of its neighbours)
                chunkRange(l, c, lo, hi);
                const glm::ivec3 n = hi - lo;
                glPixelStorei(GL_UNPACK_SKIP_PIXELS, lo.x);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, lo.y);
                glPixelStorei(GL_UNPACK_SKIP_IMAGES, lo.z);
                glTextureSubImage3D(gpu.occupancyTexture, l, lo.x, lo.y, lo.z, n.x, n.y, n.z, GL_RED_INTEGER,
                                    GL_UNSIGNED_BYTE, gpu.occ[l].data());
                m_stats.bytesUploaded += size_t(n.x) * n.y * n.z;
            }
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_IMAGES, 0);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    m_stats.occupancyMs += ms;
    const int role = int(obj.terrainRole) == 1 ? 1 : int(obj.terrainRole) == 2 ? 2 : 0;
    OccupancyTiming& tm = m_occTiming[size_t(role)];
    if (all) { tm.fullMs += ms; ++tm.fullBuilds; }
    else { tm.partialMs += ms; ++tm.partialBuilds; tm.partialChunks += count; }
}

void VoxelRenderer::renderShadows(std::span<VoxelObject* const> objects, const Camera& camera,
                                  float aspect, const VoxelRenderSettings& s, float alpha) {
    ensureShadowMap(s.shadowMapSize);
    const glm::vec3 sunDir = glm::normalize(s.sunDirection);
    const glm::vec3 up = std::abs(sunDir.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
    const glm::mat4 lightView = glm::lookAt(glm::vec3(0.0f), -sunDir, up);
    const float casterRange = 500.0f; // how far toward the sun shadow casters are picked up

    // Split distances: blend of logarithmic and uniform.
    const float n = camera.nearPlane, f = std::min(s.shadowDistance, camera.farPlane);
    float splits[kCascades + 1];
    splits[0] = n;
    for (int i = 1; i <= kCascades; ++i) {
        float t = float(i) / kCascades;
        splits[i] = glm::mix(n + (f - n) * t, n * std::pow(f / n, t), s.cascadeSplitLambda);
    }

    // Per-object world bounding spheres, for culling against each cascade.
    struct Bounds { glm::vec3 lightPos; float radius; };
    std::vector<Bounds> bounds;
    bounds.reserve(objects.size());
    for (const auto& o : objects) {
        glm::vec3 center = glm::vec3(o->interpolatedLocalToWorld(alpha) * glm::vec4(glm::vec3(o->dims()) * 0.5f, 1.0f));
        bounds.push_back({glm::vec3(lightView * glm::vec4(center, 1.0f)), glm::length(o->worldSize()) * 0.5f});
    }

    // Far terrain tiles under the near tiles don't cast: the near tiles do, and the two would
    // shadow each other.
    // coarseTerrainShadows: in cascades 1+ it's the other way round. The far tiles under the near
    // area cast (pushed back a little, see uCasterOffset) and the near tiles don't: far tiles are
    // 8x fewer voxels to march, and near tiles streaming in or being edited don't invalidate the
    // outer cascades. Cascade 0 keeps the near tiles at full detail.
    std::vector<char> skipShadow(objects.size(), 0), farUnderNear(objects.size(), 0);
    const bool coarseShadows = s.coarseTerrainShadows && m_terrain;
    if (m_terrain) {
        const glm::vec2 focus = m_terrain->fadeFocus();
        const float reach = m_terrain->fadeRange().y;
        for (size_t i = 0; i < objects.size(); ++i) {
            const VoxelObject* o = objects[i];
            if (o->terrainRole != VoxelObject::TerrainRole::Far) continue;
            if (!s.farTerrainShadows) { skipShadow[i] = 1; continue; } // profiling switch
            const glm::vec2 half = glm::vec2(o->worldSize().x, o->worldSize().z) * 0.5f;
            const glm::vec2 c(o->position.x, o->position.z);
            const glm::vec2 d = glm::max(glm::abs(focus - c) - half, glm::vec2(0.0f));
            skipShadow[i] = glm::length(d) < reach ? 1 : 0;
            farUnderNear[i] = skipShadow[i];
        }
    }

    const float tanY = std::tan(camera.fovY * 0.5f), tanX = tanY * aspect;
    const glm::vec3 fwd = camera.forward(), right = camera.right(), camUp = camera.up();

    glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
    glViewport(0, 0, m_shadowSize, m_shadowSize);
    glCullFace(GL_BACK); // front faces as seen from the sun; rays start on them
    const bool earlyZ = s.earlyZ && m_shadowFrontShader.valid();
    Shader& sh = earlyZ ? m_shadowFrontShader : m_shadowShader;
    // Nearest to the sun first, so early depth testing rejects what is behind.
    std::vector<size_t> order(objects.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    if (earlyZ)
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return bounds[a].lightPos.z > bounds[b].lightPos.z; });
    sh.bind();
    sh.set("uVoxels", 0);
    sh.set("uPalette", 1);
    sh.set("uMaterials", 3);
    sh.set("uSkipEmpty", s.skipEmpty ? 1 : 0);

    // Static casters (static bodies and terrain) are drawn into a per-cascade cache, which is
    // copied into the live map each frame; dynamic bodies are drawn over it. The cache is redrawn
    // only when the cascade's box, the sun or a static caster in it changed. The box only moves
    // when the camera has drifted more than shadowCacheMargin of its radius (it's made that much
    // bigger, so the view slice always stays inside), so walking around mostly reuses it.
    const bool caching = s.shadowCache;
    const float margin = caching ? std::max(s.shadowCacheMargin, 0.0f) : 0.0f;
    auto drawCaster = [&](size_t i, int c, int pass) {
        const VoxelObject* o = objects[i];
        const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
        sh.set("uModel", model);
        sh.set("uDims", glm::vec3(o->dims()));
        sh.set("uVoxelSize", o->voxelSize());
        sh.set("uShadowOpaqueOnly", o->terrainRole != VoxelObject::TerrainRole::None ? 1 : 0);
        sh.set("uLightDirLocal", glm::normalize(glm::mat3(glm::inverse(model)) * -sunDir));
        sh.set("uCasterOffset", coarseShadows && c > 0 && farUnderNear[i] ? s.coarseShadowBias : 0.0f);
        bindVolume(*o->m_gpu);
        glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
        if (pass == 0) {
            ++m_stats.shadowCascadeDrawn[c];
            if (o->terrainRole == VoxelObject::TerrainRole::Far) ++m_stats.shadowCascadeFarDrawn[c];
        }
    };
    auto drawCasters = [&](const std::vector<size_t>& list, int c) {
        for (int pass = 0; pass < 2; ++pass) {
            setShadowPass(sh, pass);
            for (size_t i : list) {
                if (pass == 1 && (!m_glassTint || !castsTint(*objects[i]))) continue;
                drawCaster(i, c, pass);
            }
        }
    };
    auto attach = [&](unsigned depth, unsigned tint, int layer) {
        glNamedFramebufferTextureLayer(m_shadowFbo, GL_DEPTH_ATTACHMENT, depth, 0, layer);
        glNamedFramebufferTextureLayer(m_shadowFbo, GL_COLOR_ATTACHMENT0, tint, 0, layer);
    };

    // 1. Plan every cascade: its box, its casters, and whether its static cache must be redrawn.
    struct Plan {
        glm::vec3 lc{0.0f};
        float radius = 0.0f, texel = 0.0f;
        glm::mat4 viewProj{1.0f};
        std::vector<size_t> statics, dynamics;
        uint64_t hash = 0;
        bool redraw = true;
    };
    std::array<Plan, kCascades> plans;
    auto setBox = [&](Plan& p, glm::vec3 lc, float radius, float texel, const glm::mat4& viewProj) {
        p.lc = lc;
        p.radius = radius;
        p.texel = texel;
        p.viewProj = viewProj;
    };
    // Casters in a plan's box (the depth range is wide enough already), and the static ones' hash.
    auto cull = [&](Plan& p, int c) {
        const bool coarse = coarseShadows && c > 0;
        p.statics.clear();
        p.dynamics.clear();
        const float zNear = -p.lc.z - casterRange, zFar = -p.lc.z + p.radius;
        uint64_t h = 1469598103934665603ull;
        hashValue(h, p.viewProj);
        hashValue(h, m_glassTint);
        hashValue(h, earlyZ);
        hashValue(h, s.skipEmpty);
        hashValue(h, coarse);
        if (coarse) hashValue(h, s.coarseShadowBias);
        for (size_t i : order) {
            const VoxelObject* o = objects[i];
            if (o->solidCount() == 0 || !o->m_gpu) continue;
            if (coarse ? (o->terrainRole == VoxelObject::TerrainRole::Near || (skipShadow[i] && !farUnderNear[i]))
                       : skipShadow[i] != 0)
                continue;
            const Bounds& b = bounds[i];
            if (std::abs(b.lightPos.x - p.lc.x) > p.radius + b.radius || std::abs(b.lightPos.y - p.lc.y) > p.radius + b.radius ||
                -b.lightPos.z > zFar + b.radius || -b.lightPos.z < zNear - b.radius)
                continue;
            if (caching && o->dynamic) { p.dynamics.push_back(i); continue; }
            p.statics.push_back(i);
            hashValue(h, o->m_gpu->id);
            hashValue(h, o->m_gpu->version);
            hashValue(h, o->position);
            hashValue(h, o->rotation);
        }
        p.hash = h;
    };
    for (int c = 0; c < kCascades; ++c) {
        // Bounding sphere of this slice of the view frustum. A sphere keeps the cascade size
        // constant while the camera turns, which (with texel snapping) stops shimmering.
        glm::vec3 corners[8];
        int k = 0;
        for (float d : {splits[c], splits[c + 1]})
            for (int sy : {-1, 1})
                for (int sx : {-1, 1})
                    corners[k++] = camera.position + fwd * d + right * (float(sx) * tanX * d) + camUp * (float(sy) * tanY * d);
        glm::vec3 center(0.0f);
        for (auto& p : corners) center += p / 8.0f;
        float sliceRadius = 0.0f;
        for (auto& p : corners) sliceRadius = std::max(sliceRadius, glm::length(p - center));
        const float radius = std::ceil(sliceRadius * (1.0f + margin) * 16.0f) / 16.0f;
        const float texel = 2.0f * radius / float(m_shadowSize);
        const glm::vec3 want = glm::vec3(lightView * glm::vec4(center, 1.0f));

        // Keep the cached box while the slice is still well inside it (hysteresis).
        const CascadeCache& cc = m_cascadeCache[c];
        const glm::vec3 drift = glm::abs(want - cc.lc);
        glm::vec3 lc = cc.lc;
        if (!caching || !cc.staticValid || cc.radius != radius || cc.sunDir != sunDir ||
            std::max(drift.x, std::max(drift.y, drift.z)) > margin * sliceRadius)
            lc = {std::floor(want.x / texel) * texel, std::floor(want.y / texel) * texel, want.z};
        const float zNear = -lc.z - casterRange, zFar = -lc.z + radius;
        Plan& p = plans[size_t(c)];
        setBox(p, lc, radius, texel,
               glm::ortho(lc.x - radius, lc.x + radius, lc.y - radius, lc.y + radius, zNear, zFar) * lightView);
        cull(p, c);
        p.redraw = !caching || !cc.staticValid || cc.hash != p.hash;
        m_cascadeSplits[c] = splits[c + 1];
    }

    // 2. Redraw budget: cascade 0 (where shadows are sharpest) always, then at most
    //    shadowCacheMaxRedraws of the others, the longest waiting first. A cascade that waits keeps
    //    its old box and cache for now (its shadows lag a frame or two), so redraws spread over frames.
    // Far cascades whose box and sun are unchanged wait shadowFarRedrawFrames between redraws.
    if (caching && s.shadowFarRedrawFrames > 0) {
        for (int c = 2; c < kCascades; ++c) {
            Plan& p = plans[size_t(c)];
            CascadeCache& cc = m_cascadeCache[c];
            if (!p.redraw || !cc.staticValid || cc.sunDir != sunDir || cc.lc != p.lc || cc.radius != p.radius) continue;
            if (cc.sinceRedraw >= s.shadowFarRedrawFrames) continue;
            p.redraw = false; // keep the cached content (and box) a little longer
        }
    }
    if (caching && s.shadowCacheMaxRedraws > 0) {
        std::vector<int> waiting;
        for (int c = 1; c < kCascades; ++c)
            if (plans[size_t(c)].redraw && m_cascadeCache[c].staticValid) waiting.push_back(c);
        std::sort(waiting.begin(), waiting.end(), [&](int a, int b) { return m_cascadeCache[a].age > m_cascadeCache[b].age; });
        for (size_t w = size_t(s.shadowCacheMaxRedraws); w < waiting.size(); ++w) {
            const int c = waiting[w];
            CascadeCache& cc = m_cascadeCache[c];
            Plan& p = plans[size_t(c)];
            setBox(p, cc.lc, cc.radius, cc.texel, cc.viewProj);
            cull(p, c); // for the dynamic bodies in the old box
            p.redraw = false;
            ++cc.age;
        }
    }

    // 3. Draw.
    for (int c = 0; c < kCascades; ++c) {
        Plan& p = plans[size_t(c)];
        CascadeCache& cc = m_cascadeCache[c];
        ++cc.sinceRedraw;
        m_lightViewProj[c] = p.viewProj;
        m_cascadeTexelWorld[c] = p.texel;
        sh.set("uViewProj", p.viewProj);
        beginTimer(kTimerCascade0 + c);
        if (!caching) {
            attach(m_shadowDepth, m_shadowTint, c);
            beginShadowLayer();
            drawCasters(p.statics, c);
            endShadowLayer();
            cc.staticValid = false;
        } else {
            if (p.redraw) {
                attach(m_shadowCacheDepth, m_shadowCacheTint, c);
                beginShadowLayer();
                drawCasters(p.statics, c);
                endShadowLayer();
                cc.lc = p.lc;
                cc.radius = p.radius;
                cc.texel = p.texel;
                cc.viewProj = p.viewProj;
                cc.sunDir = sunDir;
                cc.hash = p.hash;
                cc.staticValid = true;
                cc.age = 0;
                cc.sinceRedraw = 0;
                ++m_stats.shadowCascadesRedrawn;
            }
            glCopyImageSubData(m_shadowCacheDepth, GL_TEXTURE_2D_ARRAY, 0, 0, 0, c, m_shadowDepth, GL_TEXTURE_2D_ARRAY, 0,
                               0, 0, c, m_shadowSize, m_shadowSize, 1);
            glCopyImageSubData(m_shadowCacheTint, GL_TEXTURE_2D_ARRAY, 0, 0, 0, c, m_shadowTint, GL_TEXTURE_2D_ARRAY, 0,
                               0, 0, c, m_shadowSize, m_shadowSize, 1);
            if (!p.dynamics.empty()) {
                attach(m_shadowDepth, m_shadowTint, c);
                drawCasters(p.dynamics, c);
                endShadowLayer();
            }
        }
        endTimer();
    }
}

void VoxelRenderer::render(std::span<const std::unique_ptr<VoxelObject>> objects, std::span<const PointLight> lights,
                           const Camera& camera, float aspect, const VoxelRenderSettings& s, float alpha) {
    m_stats = {};
    m_glassTint = s.glassTint;
    m_skipEmpty = s.skipEmpty;
    m_nearOpaqueBits = s.coarseDepth;
    if (s.gpuTimers != m_timersOn) {
        // Switching on or off: forget queries in flight, nothing stale is shown.
        for (auto& slot : m_queryUsed)
            for (bool& u : slot) u = false;
        m_gpuValid = false;
        m_timersOn = s.gpuTimers;
    }
    if (m_timersOn) {
        collectTimers();
        glQueryCounter(m_queries[m_querySlot][kTimerCount], GL_TIMESTAMP);
        m_queryUsed[m_querySlot][kTimerCount] = true;
    }
    m_stats.gpuValid = m_timersOn && m_gpuValid;
    if (m_stats.gpuValid) {
        for (int c = 0; c < kCascades; ++c) {
            m_stats.gpuShadowCascadeMs[c] = m_gpuMs[kTimerCascade0 + c];
            m_stats.gpuShadowMs += m_gpuMs[kTimerCascade0 + c];
        }
        m_stats.gpuPointShadowMs = m_gpuMs[kTimerPointShadows];
        m_stats.gpuClusterMs = m_gpuMs[kTimerClusters];
        m_stats.gpuCoarseMs = m_gpuMs[kTimerCoarse];
        m_stats.gpuMainMs = m_gpuMs[kTimerMain];
        m_stats.gpuSkyGroundMs = m_gpuMs[kTimerSkyGround];
        m_stats.gpuGlassMs = m_gpuMs[kTimerGlass];
        m_stats.gpuSsaoMs = m_gpuMs[kTimerSsao];
        m_stats.gpuCompositeMs = m_gpuMs[kTimerComposite];
        m_stats.gpuTotalMs = m_gpuTotalMs;
    }
    // Close the frame's timestamp pair on every return path below.
    struct EndStamp {
        VoxelRenderer* r;
        ~EndStamp() {
            if (!r->m_timersOn) return;
            glQueryCounter(r->m_queries[r->m_querySlot][kTimerCount + 1], GL_TIMESTAMP);
            r->m_queryUsed[r->m_querySlot][kTimerCount + 1] = true;
            r->m_querySlot = (r->m_querySlot + 1) % kQuerySlots;
        }
    } endStamp{this};
    // Everything drawn in the main and sun shadow passes: the scene plus far terrain tiles.
    m_drawList.clear();
    for (const auto& o : objects) m_drawList.push_back(o.get());
    if (m_terrain) m_drawList.insert(m_drawList.end(), m_terrain->lodObjects().begin(), m_terrain->lodObjects().end());
    {
        // Edits to volumes already on the GPU go up now (they are on screen). New volumes go up
        // nearest first within uploadBudgetMs, at least one a frame; the rest wait (not drawn yet).
        std::vector<std::pair<float, VoxelObject*>> fresh;
        for (VoxelObject* o : m_drawList) {
            if (o->solidCount() == 0) continue;
            if (!o->m_gpu) fresh.push_back({glm::length(o->position - camera.position) - glm::length(o->worldSize()) * 0.5f, o});
            else if (o->voxelsDirty() || o->paletteDirty()) upload(*o);
        }
        // Far tiles waiting to replace shown ones: uploaded here, drawn once Terrain swaps them in.
        if (m_terrain)
            for (VoxelObject* o : m_terrain->lodStaged())
                fresh.push_back({glm::length(o->position - camera.position) - glm::length(o->worldSize()) * 0.5f, o});
        std::sort(fresh.begin(), fresh.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        const auto start = std::chrono::steady_clock::now();
        for (size_t i = 0; i < fresh.size(); ++i) {
            const float spent = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (i > 0 && s.uploadBudgetMs > 0.0f && spent >= s.uploadBudgetMs) {
                m_stats.uploadsDeferred = int(fresh.size() - i);
                break;
            }
            upload(*fresh[i].second);
        }
    }
    {
        const auto t0 = std::chrono::steady_clock::now();
        m_stats.volumesDeleted = GpuVolume::collectRetired(0.5f);
        m_stats.deleteMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
    m_stats.terrainLodDrawn = m_terrain ? int(m_terrain->lodObjects().size()) : 0;
    for (VoxelObject* o : m_drawList) {
        if (!o->m_gpu) continue;
        const glm::ivec3 d = o->m_gpu->dims;
        const size_t bytes = size_t(d.x) * size_t(d.y) * size_t(d.z);
        m_stats.voxelTextureBytes += bytes;
        if (o->terrainRole == VoxelObject::TerrainRole::Far) m_stats.farVoxelTextureBytes += bytes;
        m_stats.occupancyBytes += o->m_gpu->occupancyBytes();
    }

    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    GLint prevFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    if (viewport[2] <= 0 || viewport[3] <= 0) return; // minimized

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
    glBindVertexArray(m_cubeVao);

    // --- 1. Shadow cascades ------------------------------------------------
    if (s.shadows && m_shadowShader.valid()) renderShadows(m_drawList, camera, aspect, s, alpha);
    else ensureShadowMap(s.shadowMapSize);

    // --- 1b. Point lights and their cube shadow maps ---------------------------
    ensurePointShadows(s.pointShadowSize);
    gatherLights(objects, lights, camera, aspect, s, alpha);
    glBindVertexArray(m_cubeVao);
    beginTimer(kTimerPointShadows);
    renderPointShadows(objects, alpha);
    endTimer();
    beginTimer(kTimerClusters);
    buildLightClusters(camera, aspect, s);
    endTimer();

    // --- 2. Scene into offscreen buffers -------------------------------------
    ensureSceneTargets(viewport[2], viewport[3]);
    // Reversed Z (see Camera::projection): clear to 0 (far), nearer surfaces have bigger depth.
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    const glm::mat4 proj = camera.projection(aspect), view = camera.view();
    const glm::mat4 viewProj = proj * view;
    // Unprojection without the camera's translation: precise far from the origin (sky, fog).
    const glm::mat4 invViewProjRel = glm::inverse(proj * glm::mat4(glm::mat3(view)));
    glBindTextureUnit(2, m_shadowDepth);
    glBindTextureUnit(9, m_pointShadowDepth);
    glBindTextureUnit(10, m_shadowTint);
    glBindTextureUnit(11, m_pointShadowTint);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_lightBuffer);

    // Visible objects (frustum culled; far terrain is most of what gets skipped), split into
    // boxes the camera is outside of and boxes it is inside of (or close enough that the near
    // plane cuts them).
    struct Visible { VoxelObject* o; glm::mat4 model; float dist; };
    std::vector<Visible> outside, inside;
    const bool earlyZ = s.earlyZ && m_frontShader.valid(); // off: every box with back faces, unsorted (the old path)
    if (m_shader.valid()) {
        updateTileMask(camera);
        const auto planes = frustumPlanes(viewProj, true);
        // Farthest point of the near plane from the camera (its corners), plus some slack.
        const float tanNY = std::tan(camera.fovY * 0.5f), tanNX = tanNY * aspect;
        const float nearReach = 1.1f * camera.nearPlane * std::sqrt(1.0f + tanNX * tanNX + tanNY * tanNY);
        for (VoxelObject* o : m_drawList) {
            if (o->solidCount() == 0 || !o->m_gpu) continue;
            const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
            const glm::vec3 center = glm::vec3(model * glm::vec4(glm::vec3(o->dims()) * 0.5f, 1.0f));
            const float radius = glm::length(o->worldSize()) * 0.5f;
            if (!sphereVisible(planes, center, radius)) continue;
            if (s.cullHiddenFarTerrain && o->terrainRole == VoxelObject::TerrainRole::Far && farTileHidden(*o, model)) {
                ++m_stats.farObjectsCulled;
                continue;
            }
            const glm::vec3 camLocal = glm::vec3(glm::inverse(model) * glm::vec4(camera.position, 1.0f));
            const float margin = nearReach / o->voxelSize();
            const bool in = glm::all(glm::greaterThan(camLocal, glm::vec3(-margin))) &&
                            glm::all(glm::lessThan(camLocal, glm::vec3(o->dims()) + margin));
            (in || !earlyZ ? inside : outside).push_back({o, model, glm::length(center - camera.position) - radius});
        }
        // Front to back, so early depth testing rejects as much as possible.
        std::sort(outside.begin(), outside.end(), [](const Visible& a, const Visible& b) { return a.dist < b.dist; });
    }

    // --- 2a. Coarse depth pre-pass (see voxel_coarse.frag) ----------------------
    const bool coarse = s.coarseDepth && m_coarseShader.valid() && m_shader.valid() && !(inside.empty() && outside.empty());
    if (coarse) {
        beginTimer(kTimerCoarse);
        const int div = std::clamp(s.coarseDepthDiv, 1, 16);
        const glm::ivec2 size((m_width + div - 1) / div, (m_height + div - 1) / div);
        if (size != m_coarseSize || !m_coarseFbo) {
            deleteTargets({&m_coarseFbo}, {&m_coarseTex});
            glCreateTextures(GL_TEXTURE_2D, 1, &m_coarseTex);
            glTextureStorage2D(m_coarseTex, 1, GL_R32F, size.x, size.y);
            glTextureParameteri(m_coarseTex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTextureParameteri(m_coarseTex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glCreateFramebuffers(1, &m_coarseFbo);
            glNamedFramebufferTexture(m_coarseFbo, GL_COLOR_ATTACHMENT0, m_coarseTex, 0);
            m_coarseSize = size;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, m_coarseFbo);
        glViewport(0, 0, size.x, size.y);
        const float clearFar[4] = {1e30f, 0, 0, 0};
        glClearBufferfv(GL_COLOR, 0, clearFar);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glEnable(GL_DEPTH_CLAMP); // nothing clipped at the near or far plane: every covered pixel gets written
        glEnable(GL_BLEND);
        glBlendEquation(GL_MIN);
        glCullFace(GL_FRONT); // back faces: covers the box whether the camera is inside it or not
        // How far apart (radians) a full-resolution pixel's ray and its coarse pixel's ray can be:
        // half a coarse pixel on each axis, rounded up generously.
        const float pixelAngle = 2.0f * std::tan(camera.fovY * 0.5f) / float(m_height);
        const float footprint = (0.75f * float(div) + 0.5f) * pixelAngle;
        Shader& cs = m_coarseShader;
        cs.bind();
        cs.set("uViewProj", viewProj);
        cs.set("uCameraPos", camera.position);
        cs.set("uVoxels", 0);
        for (const std::vector<Visible>* list : {&inside, &outside})
            for (const Visible& v : *list) {
                VoxelObject* o = v.o;
                const glm::vec3 d(o->dims());
                float farthest = 0.0f;
                for (int i = 0; i < 8; ++i)
                    farthest = std::max(farthest, glm::length(glm::vec3(v.model * glm::vec4(d * glm::vec3(i & 1, (i >> 1) & 1, (i >> 2) & 1), 1.0f)) - camera.position));
                // Separation (voxels) of the two rays anywhere in the box grown by the biggest brick.
                const float need = (farthest / o->voxelSize() + 16.0f * 1.7321f) * footprint;
                int level = 0;
                while (level < GpuVolume::kOccLevels && float(4 << level) < need) ++level;
                if (level == GpuVolume::kOccLevels) level = -1; // too far for any brick size: box only
                if (level >= 0) ensureNearOpaque(*o->m_gpu);
                cs.set("uCoarseLevel", level);
                cs.set("uDilate", level >= 0 ? float(4 << level) : need * 1.1f + 1.0f);
                cs.set("uModel", v.model);
                cs.set("uInvModel", glm::inverse(v.model));
                cs.set("uDims", d);
                cs.set("uVoxelSize", o->voxelSize());
                bindVolume(*o->m_gpu);
                glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
            }
        cs.set("uDilate", 0.0f);
        glCullFace(GL_BACK);
        glBlendEquation(GL_FUNC_ADD);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_CLAMP);
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
        endTimer();
    }
    m_stats.coarseBytes = coarse ? size_t(m_coarseSize.x) * m_coarseSize.y * 4 : 0;

    beginTimer(kTimerMain);
    glBindFramebuffer(GL_FRAMEBUFFER, m_sceneFbo);
    glViewport(0, 0, m_width, m_height);
    const float zero[4] = {0, 0, 0, 0};
    for (int i = 0; i < 3; ++i) glClearBufferfv(GL_COLOR, i, zero);
    glClearBufferfv(GL_DEPTH, 0, zero);
    glDepthFunc(GL_GREATER);

    if (m_shader.valid()) {
        glBindTextureUnit(15, m_tileMask);
        if (coarse) glBindTextureUnit(17, m_coarseTex);
        auto setPassUniforms = [&](Shader& sh) {
            sh.bind();
            setLightingUniforms(sh, s, camera);
            sh.set("uViewProj", viewProj);
            sh.set("uSelfShadows", s.selfShadows ? 1 : 0);
            sh.set("uAmbientOcclusion", s.ambientOcclusion ? 1 : 0);
            sh.set("uShowNormals", s.showNormals ? 1 : 0);
            sh.set("uVoxels", 0);
            sh.set("uPalette", 1);
            sh.set("uMaterials", 3);
            sh.set("uSkipEmpty", s.skipEmpty ? 1 : 0);
            sh.set("uTerrainEarlyTest", s.terrainEarlyTest ? 1 : 0);
            sh.set("uCoarseDepth", coarse ? 1 : 0);
            sh.set("uCoarseScale", glm::vec2(m_coarseSize) / glm::vec2(float(m_width), float(m_height)));
            setTerrainFadeUniforms(sh);
        };

        auto draw = [&](Shader& sh, const Visible& v) {
            VoxelObject* o = v.o;
            sh.set("uModel", v.model);
            sh.set("uInvModel", glm::inverse(v.model));
            sh.set("uDims", glm::vec3(o->dims()));
            sh.set("uVoxelSize", o->voxelSize());
            sh.set("uSmoothNormals", o->smoothNormals ? 1 : 0);
            sh.set("uTerrainRole", int(o->terrainRole));
            sh.set("uShadowOpaqueOnly", o->terrainRole != VoxelObject::TerrainRole::None ? 1 : 0);
            bindVolume(*o->m_gpu);
            glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
            ++m_stats.objectsDrawn;
            if (o->terrainRole == VoxelObject::TerrainRole::Far) ++m_stats.farObjectsDrawn;
        };
        // Boxes around the camera: back faces, so the ray still starts correctly inside the box.
        // gl_FragDepth is nearer than the face here, so no early depth test for these.
        if (!inside.empty()) {
            setPassUniforms(m_shader);
            glCullFace(GL_FRONT);
            for (const Visible& v : inside) draw(m_shader, v);
            m_stats.insideObjectsDrawn = int(inside.size());
        }
        // Everything else: front faces with conservative depth (voxel_front.frag), so hidden
        // fragments are rejected before the raymarch.
        Shader& front = m_frontShader.valid() ? m_frontShader : m_shader;
        if (!outside.empty()) {
            setPassUniforms(front);
            glCullFace(&front == &m_frontShader ? GL_BACK : GL_FRONT);
            for (const Visible& v : outside) draw(front, v);
        }
        glCullFace(GL_BACK);
        renderParticles(s, camera, viewProj);
        endTimer();

        // Diagnostic: the same draws again with the counting shader (draws nothing; see voxel.frag).
        if (s.countFragments && m_countShader.valid()) {
            if (!m_fragCounterBuffer) {
                glCreateBuffers(1, &m_fragCounterBuffer);
                glNamedBufferStorage(m_fragCounterBuffer, sizeof(m_stats.fragCounts), nullptr, GL_DYNAMIC_STORAGE_BIT);
            }
            GLint sw = 0, sh = 0;
            if (m_softDepth) {
                glGetTextureLevelParameteriv(m_softDepth, 0, GL_TEXTURE_WIDTH, &sw);
                glGetTextureLevelParameteriv(m_softDepth, 0, GL_TEXTURE_HEIGHT, &sh);
            }
            if (sw != m_width || sh != m_height) {
                glDeleteTextures(1, &m_softDepth);
                glCreateTextures(GL_TEXTURE_2D, 1, &m_softDepth);
                glTextureStorage2D(m_softDepth, 1, GL_R32UI, m_width, m_height);
            }
            const uint32_t zeroU = 0;
            glClearTexImage(m_softDepth, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, &zeroU);
            glClearNamedBufferData(m_fragCounterBuffer, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zeroU);
            glBindImageTexture(0, m_softDepth, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, m_fragCounterBuffer);
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glDepthMask(GL_FALSE);
            glDisable(GL_DEPTH_TEST);
            setPassUniforms(m_countShader);
            auto replay = [&](const std::vector<Visible>& list, bool emulateEarlyZ) {
                m_countShader.set("uEmulateEarlyZ", emulateEarlyZ ? 1 : 0);
                for (const Visible& v : list) {
                    VoxelObject* o = v.o;
                    m_countShader.set("uModel", v.model);
                    m_countShader.set("uInvModel", glm::inverse(v.model));
                    m_countShader.set("uDims", glm::vec3(o->dims()));
                    m_countShader.set("uVoxelSize", o->voxelSize());
                    m_countShader.set("uSmoothNormals", o->smoothNormals ? 1 : 0);
                    m_countShader.set("uTerrainRole", int(o->terrainRole));
                    bindVolume(*o->m_gpu);
                    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
                    // Draws in order, like the depth test: each sees the depth of the ones before.
                    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
                }
            };
            glCullFace(GL_FRONT);
            replay(inside, false);
            glCullFace(&front == &m_frontShader ? GL_BACK : GL_FRONT);
            replay(outside, &front == &m_frontShader);
            glCullFace(GL_BACK);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glEnable(GL_DEPTH_TEST);
            glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
            glGetNamedBufferSubData(m_fragCounterBuffer, 0, sizeof(m_stats.fragCounts), m_stats.fragCounts);
            m_stats.fragCountsValid = true;
        }
    } else {
        endTimer();
    }

    beginTimer(kTimerSkyGround);
    glBindVertexArray(m_emptyVao);
    glDisable(GL_CULL_FACE);
    if (s.drawGround && m_groundShader.valid()) {
        m_groundShader.bind();
        setLightingUniforms(m_groundShader, s, camera);
        m_groundShader.set("uViewProj", viewProj);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    if (s.drawSky && m_skyShader.valid()) {
        glDepthFunc(GL_GEQUAL); // at the far plane: only where nothing else was drawn
        m_skyShader.bind();
        setLightingUniforms(m_skyShader, s, camera);
        m_skyShader.set("uInvViewProj", invViewProjRel);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDepthFunc(GL_GREATER);
    }
    endTimer();

    // --- 2b. Glass over the opaque scene ---------------------------------------
    beginTimer(kTimerGlass);
    renderGlass(objects, viewProj, s, camera, alpha);
    endTimer();
    glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE); // back to normal for overlays and shadows
    glDepthFunc(GL_LESS);
    glBindVertexArray(m_emptyVao);
    glDisable(GL_CULL_FACE);

    // --- 3. SSAO + blur ------------------------------------------------------
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    const glm::mat4 invProj = glm::inverse(proj);
    glBindTextureUnit(4, m_depth);
    glBindTextureUnit(5, m_normal);
    const int aoScale = s.ssaoHalfRes ? 2 : 1;
    const bool temporal = s.ssaoTemporal && m_ssaoTemporalShader.valid();
    if (s.ssao && m_ssaoShader.valid() && m_blurShader.valid()) {
        ensureAoTargets(aoScale);
        if (!temporal) m_aoHistValid = false;
        beginTimer(kTimerSsao);
        glViewport(0, 0, m_aoSize.x, m_aoSize.y);
        glBindFramebuffer(GL_FRAMEBUFFER, m_aoFbo);
        m_ssaoShader.bind();
        m_ssaoShader.set("uScale", aoScale);
        // Golden-angle step per frame: temporal accumulation then averages many kernel rotations.
        m_ssaoShader.set("uFrameAngle", temporal ? float(m_frameIndex % 64u) * 2.39996323f : 0.0f);
        m_ssaoShader.set("uDepth", 4);
        m_ssaoShader.set("uNormal", 5);
        m_ssaoShader.set("uProj", proj);
        m_ssaoShader.set("uInvProj", invProj);
        m_ssaoShader.set("uView", glm::mat3(view));
        for (int i = 0; i < 16; ++i) m_ssaoShader.set("uKernel[" + std::to_string(i) + "]", m_ssaoKernel[i]);
        m_ssaoShader.set("uRadius", s.ssaoRadius);
        m_ssaoShader.set("uStrength", s.ssaoStrength);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        unsigned blurSource = m_ao;
        if (temporal) {
            const int cur = m_aoHistIndex ^ 1;
            glBindFramebuffer(GL_FRAMEBUFFER, m_aoHistFbo[cur]);
            glBindTextureUnit(8, m_ao);
            glBindTextureUnit(9, m_aoHist[m_aoHistIndex]);
            m_ssaoTemporalShader.bind();
            m_ssaoTemporalShader.set("uAO", 8);
            m_ssaoTemporalShader.set("uHistory", 9);
            m_ssaoTemporalShader.set("uDepth", 4);
            m_ssaoTemporalShader.set("uNormal", 5);
            m_ssaoTemporalShader.set("uInvViewProj", glm::inverse(viewProj));
            m_ssaoTemporalShader.set("uViewProj", viewProj);
            m_ssaoTemporalShader.set("uPrevViewProj", m_prevViewProj);
            m_ssaoTemporalShader.set("uScale", aoScale);
            m_ssaoTemporalShader.set("uHistoryValid", m_aoHistValid ? 1 : 0);
            m_ssaoTemporalShader.set("uBlend", glm::clamp(s.ssaoTemporalBlend, 0.01f, 1.0f));
            glDrawArrays(GL_TRIANGLES, 0, 3);
            m_aoHistIndex = cur;
            m_aoHistValid = true;
            blurSource = m_aoHist[cur];
        }

        glBindFramebuffer(GL_FRAMEBUFFER, m_aoBlurFbo);
        glBindTextureUnit(8, blurSource);
        m_blurShader.bind();
        m_blurShader.set("uAO", 8);
        m_blurShader.set("uDepth", 4);
        m_blurShader.set("uInvProj", invProj);
        m_blurShader.set("uScale", aoScale);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        endTimer();
    } else {
        m_aoHistValid = false;
    }
    m_prevViewProj = viewProj;
    ++m_frameIndex;

    // --- 3b. Clouds (low resolution), split at the nearest glass -------------
    // The composite puts them in order: scene, clouds behind the glass, glass, clouds in front.
    const bool clouds = m_clouds && m_cloudSettings &&
                        m_clouds->march(camera, aspect, s, *m_cloudSettings, m_depth, m_glassDepth, {m_width, m_height});

    // --- 4. Composite into the caller's framebuffer --------------------------
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(m_emptyVao);
    beginTimer(kTimerComposite);
    if (m_compositeShader.valid()) {
        glBindTextureUnit(6, m_direct);
        glBindTextureUnit(7, m_ambient);
        glBindTextureUnit(8, m_aoBlur);
        m_compositeShader.bind();
        setLightingUniforms(m_compositeShader, s, camera);
        m_compositeShader.set("uDirect", 6);
        m_compositeShader.set("uAmbient", 7);
        m_compositeShader.set("uNormal", 5);
        m_compositeShader.set("uDepth", 4);
        m_compositeShader.set("uAO", 8);
        glBindTextureUnit(12, m_glassRadiance);
        glBindTextureUnit(13, m_glassTransmittance);
        m_compositeShader.set("uGlassRadiance", 12);
        m_compositeShader.set("uGlassTransmittance", 13);
        glBindTextureUnit(14, m_glassRefract);
        m_compositeShader.set("uGlassRefract", 14);
        m_compositeShader.set("uInvViewProj", invViewProjRel);
        m_compositeShader.set("uSSAOEnabled", s.ssao ? 1 : 0);
        m_compositeShader.set("uShowAO", s.showAO ? 1 : 0);
        m_compositeShader.set("uAOScale", m_aoScale > 0 ? m_aoScale : 1);
        m_compositeShader.set("uCloudsOn", clouds ? 1 : 0);
        m_compositeShader.set("uCloudBack", 16);
        m_compositeShader.set("uCloudFront", 17);
        m_compositeShader.set("uCloudDist", 18);
        if (clouds) {
            const CloudRenderer::Image& ci = m_clouds->image();
            glBindTextureUnit(16, ci.back);
            glBindTextureUnit(17, ci.front);
            glBindTextureUnit(18, ci.dist);
            m_compositeShader.set("uCloudLowSize", glm::vec2(ci.size));
        }
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    endTimer();

    // Leave depth as a normal pass would expect (ImGui and any later overlays).
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
}

} // namespace voxel
