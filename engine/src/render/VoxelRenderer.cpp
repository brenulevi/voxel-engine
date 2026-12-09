#include "voxel/render/VoxelRenderer.h"
#include "voxel/render/Camera.h"
#include "voxel/render/GpuVolume.h"
#include "voxel/world/VoxelObject.h"
#include "voxel/world/Terrain.h"
#include "voxel/core/Log.h"
#include <glad/gl.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <string>
#include <vector>

namespace voxel {

GpuVolume::GpuVolume(glm::ivec3 d) : dims(d) {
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
}

GpuVolume::~GpuVolume() {
    glDeleteTextures(1, &voxelTexture);
    glDeleteTextures(1, &paletteTexture);
    glDeleteTextures(1, &materialTexture);
}

namespace {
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
      m_terrainShader(shaderDir + "/terrain_lod.vert", shaderDir + "/terrain_lod.frag") {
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
    // Shared index buffer for the far terrain tiles: an N^2 vertex grid (with the skirt ring),
    // two triangles per quad.
    {
        const int N = Terrain::kLodGrid, Q = N - 1;
        std::vector<uint32_t> idx;
        idx.reserve(size_t(Q) * Q * 6);
        for (int k = 0; k < Q; ++k)
            for (int i = 0; i < Q; ++i) {
                uint32_t a = uint32_t(k * N + i), b = a + 1, c = a + uint32_t(N), d = c + 1;
                idx.insert(idx.end(), {a, c, b, b, c, d});
            }
        glCreateBuffers(1, &m_lodEbo);
        glNamedBufferStorage(m_lodEbo, GLsizeiptr(idx.size() * sizeof(uint32_t)), idx.data(), 0);
        m_lodIndexCount = int(idx.size());
        glCreateTextures(GL_TEXTURE_2D, 1, &m_tileMask);
        glTextureStorage2D(m_tileMask, 1, GL_R8, kTileMaskSize, kTileMaskSize);
        glTextureParameteri(m_tileMask, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTextureParameteri(m_tileMask, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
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
    glDeleteBuffers(1, &m_clusterCounts);
    glDeleteBuffers(1, &m_lodEbo);
    glDeleteTextures(1, &m_tileMask);
    for (auto& [id, g] : m_lodGpu) {
        glDeleteVertexArrays(1, &g.vao);
        glDeleteBuffers(1, &g.vbo);
    }
    glDeleteBuffers(1, &m_clusterLights);
    deleteTargets({&m_shadowFbo, &m_sceneFbo, &m_aoFbo, &m_aoBlurFbo, &m_pointShadowFbo, &m_glassFbo},
                  {&m_shadowDepth, &m_shadowTint, &m_direct, &m_ambient, &m_normal, &m_depth, &m_ao, &m_aoBlur,
                   &m_pointShadowDepth, &m_pointShadowTint, &m_glassRadiance, &m_glassTransmittance, &m_glassRefract});
}

void VoxelRenderer::reloadShaders() {
    for (Shader* s : {&m_shader, &m_shadowShader, &m_skyShader, &m_groundShader, &m_ssaoShader, &m_blurShader,
                      &m_compositeShader, &m_pointShadowShader, &m_clusterShader, &m_glassShader, &m_terrainShader})
        s->reload();
}

void VoxelRenderer::ensureShadowMap(int size) {
    if (size == m_shadowSize) return;
    deleteTargets({&m_shadowFbo}, {&m_shadowDepth, &m_shadowTint});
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
}

void VoxelRenderer::ensurePointShadows(int size) {
    if (size == m_pointShadowSize) return;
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

void VoxelRenderer::updateEmissive(VoxelObject& obj, bool all) {
    GpuVolume& gpu = *obj.m_gpu;
    if (int(gpu.emissive.size()) != obj.chunkCount()) {
        gpu.emissive.assign(size_t(obj.chunkCount()), {});
        all = true;
    }
    const auto& pal = obj.palette();
    bool anyLightMaterial = false;
    for (int i = 1; i < 256; ++i) anyLightMaterial |= pal.materials[size_t(i)] == Material::Light;

    auto scan = [&](int chunk) {
        GpuVolume::EmissiveCluster c;
        if (anyLightMaterial) {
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
        }
        GpuVolume::EmissiveCluster& slot = gpu.emissive[size_t(chunk)];
        gpu.emissiveCount += (c.count > 0.0f ? 1 : 0) - (slot.count > 0.0f ? 1 : 0);
        slot = c;
    };
    if (all) {
        gpu.emissiveCount = 0;
        for (auto& e : gpu.emissive) e = {};
        for (int c = 0; c < obj.chunkCount(); ++c) scan(c);
    } else {
        for (int c : obj.renderDirtyChunks()) scan(c);
    }
}

void VoxelRenderer::gatherLights(std::span<const std::unique_ptr<VoxelObject>> objects, std::span<const PointLight> lights,
                                 const Camera& camera, const VoxelRenderSettings& s, float alpha) {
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
    m_frameLights.clear();
    for (auto& c : cands) {
        if (c.shadows && slot < maxShadowed) c.gpu.params.x = float(slot++);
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
bool hasGlass(const VoxelObject& o) {
    for (size_t i = 1; i < 256; ++i)
        if (o.palette().materials[i] == Material::Glass) return true;
    return false;
}
void bindVolume(const GpuVolume& g) {
    glBindTextureUnit(0, g.voxelTexture);
    glBindTextureUnit(1, g.paletteTexture);
    glBindTextureUnit(3, g.materialTexture);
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

    glBindFramebuffer(GL_FRAMEBUFFER, m_pointShadowFbo);
    glViewport(0, 0, m_pointShadowSize, m_pointShadowSize);
    glCullFace(GL_FRONT); // back faces, so lights inside an object's box still work
    m_pointShadowShader.bind();
    m_pointShadowShader.set("uVoxels", 0);
    m_pointShadowShader.set("uPalette", 1);
    m_pointShadowShader.set("uMaterials", 3);

    for (const GpuLight& l : m_frameLights) {
        int slot = int(l.params.x);
        if (slot < 0) continue;
        const glm::vec3 pos(l.posRange);
        const float range = l.posRange.w;
        m_pointShadowShader.set("uLightPos", pos);
        m_pointShadowShader.set("uRange", range);
        m_pointShadowShader.set("uMinDist", l.params.y);

        // Objects this light can reach.
        std::vector<const VoxelObject*> nearby;
        for (const auto& o : objects) {
            if (o->solidCount() == 0 || !o->m_gpu) continue;
            glm::vec3 c = glm::vec3(o->interpolatedLocalToWorld(alpha) * glm::vec4(glm::vec3(o->dims()) * 0.5f, 1.0f));
            if (glm::length(c - pos) < range + glm::length(o->worldSize()) * 0.5f) nearby.push_back(o.get());
        }
        const glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f, 0.05f, range);
        for (int face = 0; face < 6; ++face) {
            glNamedFramebufferTextureLayer(m_pointShadowFbo, GL_DEPTH_ATTACHMENT, m_pointShadowDepth, 0, slot * 6 + face);
            glNamedFramebufferTextureLayer(m_pointShadowFbo, GL_COLOR_ATTACHMENT0, m_pointShadowTint, 0, slot * 6 + face);
            m_pointShadowShader.set("uViewProj", proj * glm::lookAt(pos, pos + kDirs[face], kUps[face]));
            beginShadowLayer();
            for (int pass = 0; pass < 2; ++pass) {
                setShadowPass(m_pointShadowShader, pass);
                for (const VoxelObject* o : nearby) {
                    if (pass == 1 && (!m_glassTint || !hasGlass(*o))) continue;
                    const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
                    m_pointShadowShader.set("uModel", model);
                    m_pointShadowShader.set("uInvModel", glm::inverse(model));
                    m_pointShadowShader.set("uDims", glm::vec3(o->dims()));
                    bindVolume(*o->m_gpu);
                    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
                }
            }
            endShadowLayer();
        }
    }
    glCullFace(GL_BACK);
}

void VoxelRenderer::renderGlass(std::span<const std::unique_ptr<VoxelObject>> objects, const glm::mat4& viewProj,
                                const VoxelRenderSettings& s, const Camera& camera, float alpha) {
    glBindFramebuffer(GL_FRAMEBUFFER, m_glassFbo);
    const float zero[4] = {0, 0, 0, 0}, one[4] = {1, 1, 1, 1};
    glClearBufferfv(GL_COLOR, 0, zero);
    glClearBufferfv(GL_COLOR, 1, one);
    glClearBufferfv(GL_COLOR, 2, zero);
    if (!s.seeThroughGlass || !m_glassShader.valid()) return;

    // No depth buffer here: the shader compares its hit against the scene depth itself.
    // Radiance adds up and transmittance multiplies, so overlapping glass needs no sorting.
    // The refraction target isn't blended: where glass objects overlap, the last one drawn wins.
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunci(0, GL_ONE, GL_ONE);
    glBlendFunci(1, GL_DST_COLOR, GL_ZERO);
    glDisablei(GL_BLEND, 2);
    glBindVertexArray(m_cubeVao);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_FRONT); // back faces, one fragment per object and pixel, camera may be inside
    m_glassShader.bind();
    setLightingUniforms(m_glassShader, s, camera);
    m_glassShader.set("uViewProj", viewProj);
    m_glassShader.set("uVoxels", 0);
    m_glassShader.set("uPalette", 1);
    m_glassShader.set("uMaterials", 3);
    m_glassShader.set("uSceneDepth", 4);
    m_glassShader.set("uInvViewProj", glm::inverse(viewProj));
    m_glassShader.set("uRefraction", s.glassRefraction ? 1 : 0);
    glBindTextureUnit(4, m_depth);
    for (const auto& o : objects) {
        if (o->solidCount() == 0 || !o->m_gpu || !hasGlass(*o)) continue;
        const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
        m_glassShader.set("uModel", model);
        m_glassShader.set("uInvModel", glm::inverse(model));
        m_glassShader.set("uDims", glm::vec3(o->dims()));
        m_glassShader.set("uVoxelSize", o->voxelSize());
        bindVolume(*o->m_gpu);
        glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
    }
    glCullFace(GL_BACK);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
}

void VoxelRenderer::syncTerrainLod() {
    // Drop meshes the terrain no longer has (or that were regenerated), upload new ones.
    const auto* tiles = m_terrain ? &m_terrain->lodTiles() : nullptr;
    for (auto it = m_lodGpu.begin(); it != m_lodGpu.end();) {
        if (tiles) {
            auto t = tiles->find(it->first);
            if (t != tiles->end() && t->second.id == it->second.id) { ++it; continue; }
        }
        glDeleteVertexArrays(1, &it->second.vao);
        glDeleteBuffers(1, &it->second.vbo);
        it = m_lodGpu.erase(it);
    }
    if (!tiles) return;
    for (const auto& [k, tile] : *tiles) {
        if (m_lodGpu.count(k) || tile.vertices.empty()) continue;
        LodGpu g;
        g.id = tile.id;
        glCreateBuffers(1, &g.vbo);
        glNamedBufferStorage(g.vbo, GLsizeiptr(tile.vertices.size() * sizeof(Terrain::LodVertex)), tile.vertices.data(), 0);
        glCreateVertexArrays(1, &g.vao);
        glVertexArrayVertexBuffer(g.vao, 0, g.vbo, 0, sizeof(Terrain::LodVertex));
        glVertexArrayElementBuffer(g.vao, m_lodEbo);
        for (unsigned a = 0; a < 3; ++a) {
            glEnableVertexArrayAttrib(g.vao, a);
            glVertexArrayAttribFormat(g.vao, a, 3, GL_FLOAT, GL_FALSE, a * sizeof(glm::vec3));
            glVertexArrayAttribBinding(g.vao, a, 0);
        }
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (const auto& v : tile.vertices) { lo = glm::min(lo, v.position); hi = glm::max(hi, v.position); }
        g.center = (lo + hi) * 0.5f;
        g.radius = glm::length(hi - lo) * 0.5f;
        m_lodGpu.emplace(k, g);
    }
}

void VoxelRenderer::drawTerrainLod(const glm::mat4& viewProj, const VoxelRenderSettings& s, const Camera& camera) {
    if (!m_terrain || m_lodGpu.empty() || !m_terrainShader.valid()) return;

    // Mask of loaded voxel tiles around the camera; the far mesh discards itself there.
    const float ts = m_terrain->tileSize();
    const glm::ivec2 origin = glm::ivec2(glm::floor(glm::vec2(camera.position.x, camera.position.z) / ts)) - kTileMaskSize / 2;
    std::vector<uint8_t> mask(size_t(kTileMaskSize) * kTileMaskSize, 0);
    for (glm::ivec2 t : m_terrain->loadedTiles()) {
        glm::ivec2 m = t - origin;
        if (m.x >= 0 && m.y >= 0 && m.x < kTileMaskSize && m.y < kTileMaskSize) mask[size_t(m.y) * kTileMaskSize + m.x] = 255;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(m_tileMask, 0, 0, 0, kTileMaskSize, kTileMaskSize, GL_RED, GL_UNSIGNED_BYTE, mask.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    // Frustum planes (Gribb-Hartmann) for culling whole tiles.
    glm::vec4 planes[6];
    const glm::mat4 m = glm::transpose(viewProj);
    planes[0] = m[3] + m[0]; planes[1] = m[3] - m[0];
    planes[2] = m[3] + m[1]; planes[3] = m[3] - m[1];
    planes[4] = m[3] + m[2]; planes[5] = m[3] - m[2];
    for (auto& p : planes) p /= glm::length(glm::vec3(p));

    m_terrainShader.bind();
    setLightingUniforms(m_terrainShader, s, camera);
    m_terrainShader.set("uViewProj", viewProj);
    m_terrainShader.set("uTileMask", 15);
    m_terrainShader.set("uMaskOrigin", origin);
    m_terrainShader.set("uMaskSize", kTileMaskSize);
    m_terrainShader.set("uTileSize", ts);
    glBindTextureUnit(15, m_tileMask);
    glDisable(GL_CULL_FACE);
    for (const auto& [k, g] : m_lodGpu) {
        bool visible = true;
        for (const auto& p : planes)
            if (glm::dot(glm::vec3(p), g.center) + p.w < -g.radius) { visible = false; break; }
        if (!visible) continue;
        glBindVertexArray(g.vao);
        glDrawElements(GL_TRIANGLES, m_lodIndexCount, GL_UNSIGNED_INT, nullptr);
        ++m_stats.terrainLodDrawn;
    }
    glEnable(GL_CULL_FACE);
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
                  {&m_direct, &m_ambient, &m_normal, &m_depth, &m_ao, &m_aoBlur, &m_glassRadiance, &m_glassTransmittance, &m_glassRefract});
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
    makeTex(m_ao, GL_R8, GL_LINEAR);
    makeTex(m_aoBlur, GL_R8, GL_LINEAR);
    makeTex(m_glassRadiance, GL_RGBA16F, GL_NEAREST);
    makeTex(m_glassTransmittance, GL_RGBA8, GL_NEAREST);
    makeTex(m_glassRefract, GL_RGBA32F, GL_NEAREST);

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
    glNamedFramebufferDrawBuffers(m_glassFbo, 3, bufs);

    glCreateFramebuffers(1, &m_aoFbo);
    glNamedFramebufferTexture(m_aoFbo, GL_COLOR_ATTACHMENT0, m_ao, 0);
    glCreateFramebuffers(1, &m_aoBlurFbo);
    glNamedFramebufferTexture(m_aoBlurFbo, GL_COLOR_ATTACHMENT0, m_aoBlur, 0);

    if (glCheckNamedFramebufferStatus(m_sceneFbo, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        log::error("Scene framebuffer incomplete");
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
}

void VoxelRenderer::upload(VoxelObject& obj) {
    if (!obj.m_gpu) obj.m_gpu = std::make_unique<GpuVolume>(obj.dims());
    GpuVolume& gpu = *obj.m_gpu;

    if (obj.voxelsDirty()) {
        const glm::ivec3 d = obj.dims();
        // Upload only the dirty chunks, reading them straight out of the full CPU array.
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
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
                                                                     mat == Material::Glass ? 1.0f : 0.0f), 0.0f, 1.0f) * 255.0f));
        }
        glTextureSubImage2D(gpu.materialTexture, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, params.data());
        m_stats.bytesUploaded += 2048;
    }
    const bool paletteChanged = obj.paletteDirty();
    updateEmissive(obj, paletteChanged || !obj.voxelsDirty());
    obj.clearDirty();
}

void VoxelRenderer::renderShadows(std::span<const std::unique_ptr<VoxelObject>> objects, const Camera& camera,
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

    const float tanY = std::tan(camera.fovY * 0.5f), tanX = tanY * aspect;
    const glm::vec3 fwd = camera.forward(), right = camera.right(), camUp = glm::cross(right, fwd);

    glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
    glViewport(0, 0, m_shadowSize, m_shadowSize);
    glCullFace(GL_BACK); // front faces as seen from the sun; rays start on them
    m_shadowShader.bind();
    m_shadowShader.set("uVoxels", 0);
    m_shadowShader.set("uPalette", 1);
    m_shadowShader.set("uMaterials", 3);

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
        float radius = 0.0f;
        for (auto& p : corners) radius = std::max(radius, glm::length(p - center));
        radius = std::ceil(radius * 16.0f) / 16.0f;

        const float texel = 2.0f * radius / float(m_shadowSize);
        glm::vec3 lc = glm::vec3(lightView * glm::vec4(center, 1.0f));
        lc.x = std::floor(lc.x / texel) * texel;
        lc.y = std::floor(lc.y / texel) * texel;
        const float zNear = -lc.z - casterRange, zFar = -lc.z + radius;
        m_lightViewProj[c] = glm::ortho(lc.x - radius, lc.x + radius, lc.y - radius, lc.y + radius, zNear, zFar) * lightView;
        m_cascadeSplits[c] = splits[c + 1];
        m_cascadeTexelWorld[c] = texel;

        glNamedFramebufferTextureLayer(m_shadowFbo, GL_DEPTH_ATTACHMENT, m_shadowDepth, 0, c);
        glNamedFramebufferTextureLayer(m_shadowFbo, GL_COLOR_ATTACHMENT0, m_shadowTint, 0, c);
        m_shadowShader.set("uViewProj", m_lightViewProj[c]);
        beginShadowLayer();
        for (int pass = 0; pass < 2; ++pass) {
            setShadowPass(m_shadowShader, pass);
            for (size_t i = 0; i < objects.size(); ++i) {
                const auto& o = objects[i];
                if (o->solidCount() == 0 || !o->m_gpu) continue;
                if (pass == 1 && (!m_glassTint || !hasGlass(*o))) continue;
                const Bounds& b = bounds[i];
                // Cull objects outside this cascade's box (the depth range is wide enough already).
                if (std::abs(b.lightPos.x - lc.x) > radius + b.radius || std::abs(b.lightPos.y - lc.y) > radius + b.radius ||
                    -b.lightPos.z > zFar + b.radius || -b.lightPos.z < zNear - b.radius)
                    continue;
                const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
                m_shadowShader.set("uModel", model);
                m_shadowShader.set("uDims", glm::vec3(o->dims()));
                m_shadowShader.set("uLightDirLocal", glm::normalize(glm::mat3(glm::inverse(model)) * -sunDir));
                bindVolume(*o->m_gpu);
                glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
            }
        }
        endShadowLayer();
    }
}

void VoxelRenderer::render(std::span<const std::unique_ptr<VoxelObject>> objects, std::span<const PointLight> lights,
                           const Camera& camera, float aspect, const VoxelRenderSettings& s, float alpha) {
    m_stats = {};
    m_glassTint = s.glassTint;
    for (const auto& o : objects)
        if (o->solidCount() > 0 && (!o->m_gpu || o->voxelsDirty() || o->paletteDirty())) upload(*o);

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
    if (s.shadows && m_shadowShader.valid()) renderShadows(objects, camera, aspect, s, alpha);
    else ensureShadowMap(s.shadowMapSize);

    // --- 1b. Point lights and their cube shadow maps ---------------------------
    ensurePointShadows(s.pointShadowSize);
    gatherLights(objects, lights, camera, s, alpha);
    glBindVertexArray(m_cubeVao);
    renderPointShadows(objects, alpha);
    buildLightClusters(camera, aspect, s);

    // --- 2. Scene into offscreen buffers -------------------------------------
    ensureSceneTargets(viewport[2], viewport[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, m_sceneFbo);
    glViewport(0, 0, m_width, m_height);
    const float zero[4] = {0, 0, 0, 0};
    for (int i = 0; i < 3; ++i) glClearBufferfv(GL_COLOR, i, zero);
    // Reversed Z (see Camera::projection): clear to 0 (far), nearer surfaces have bigger depth.
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glClearBufferfv(GL_DEPTH, 0, zero);
    glDepthFunc(GL_GREATER);

    const glm::mat4 proj = camera.projection(aspect), view = camera.view();
    const glm::mat4 viewProj = proj * view;
    glBindTextureUnit(2, m_shadowDepth);
    glBindTextureUnit(9, m_pointShadowDepth);
    glBindTextureUnit(10, m_shadowTint);
    glBindTextureUnit(11, m_pointShadowTint);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_lightBuffer);

    if (m_shader.valid()) {
        m_shader.bind();
        setLightingUniforms(m_shader, s, camera);
        m_shader.set("uViewProj", viewProj);
        m_shader.set("uSelfShadows", s.selfShadows ? 1 : 0);
        m_shader.set("uAmbientOcclusion", s.ambientOcclusion ? 1 : 0);
        m_shader.set("uShowNormals", s.showNormals ? 1 : 0);
        m_shader.set("uVoxels", 0);
        m_shader.set("uPalette", 1);
        m_shader.set("uMaterials", 3);

        // Back faces, so the ray still starts correctly when the camera is inside a box.
        glCullFace(GL_FRONT);
        for (const auto& o : objects) {
            if (o->solidCount() == 0 || !o->m_gpu) continue;
            const glm::mat4 model = o->interpolatedLocalToWorld(alpha);
            m_shader.set("uModel", model);
            m_shader.set("uInvModel", glm::inverse(model));
            m_shader.set("uDims", glm::vec3(o->dims()));
            m_shader.set("uVoxelSize", o->voxelSize());
            m_shader.set("uSmoothNormals", o->smoothNormals ? 1 : 0);
            glBindTextureUnit(0, o->m_gpu->voxelTexture);
            glBindTextureUnit(1, o->m_gpu->paletteTexture);
            glBindTextureUnit(3, o->m_gpu->materialTexture);
            glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, nullptr);
            ++m_stats.objectsDrawn;
        }
        glCullFace(GL_BACK);
    }

    syncTerrainLod();
    drawTerrainLod(viewProj, s, camera);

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
        m_skyShader.set("uInvViewProj", glm::inverse(viewProj));
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDepthFunc(GL_GREATER);
    }

    // --- 2b. Glass over the opaque scene ---------------------------------------
    renderGlass(objects, viewProj, s, camera, alpha);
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
    if (s.ssao && m_ssaoShader.valid() && m_blurShader.valid()) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_aoFbo);
        m_ssaoShader.bind();
        m_ssaoShader.set("uDepth", 4);
        m_ssaoShader.set("uNormal", 5);
        m_ssaoShader.set("uProj", proj);
        m_ssaoShader.set("uInvProj", invProj);
        m_ssaoShader.set("uView", glm::mat3(view));
        for (int i = 0; i < 16; ++i) m_ssaoShader.set("uKernel[" + std::to_string(i) + "]", m_ssaoKernel[i]);
        m_ssaoShader.set("uRadius", s.ssaoRadius);
        m_ssaoShader.set("uStrength", s.ssaoStrength);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        glBindFramebuffer(GL_FRAMEBUFFER, m_aoBlurFbo);
        glBindTextureUnit(8, m_ao);
        m_blurShader.bind();
        m_blurShader.set("uAO", 8);
        m_blurShader.set("uDepth", 4);
        m_blurShader.set("uInvProj", invProj);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // --- 4. Composite into the caller's framebuffer --------------------------
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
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
        m_compositeShader.set("uInvViewProj", glm::inverse(viewProj));
        m_compositeShader.set("uSSAOEnabled", s.ssao ? 1 : 0);
        m_compositeShader.set("uShowAO", s.showAO ? 1 : 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // Leave depth as a normal pass would expect (ImGui and any later overlays).
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
}

} // namespace voxel
