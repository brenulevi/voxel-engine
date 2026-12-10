#include "voxel/render/CloudRenderer.h"
#include "voxel/render/Camera.h"
#include "voxel/render/VoxelRenderer.h"
#include <glad/gl.h>
#include <algorithm>
#include <cmath>

namespace voxel {

namespace {
constexpr int kBrick = 8;

// std140 layout of CloudShadowBlock (cloud_shadow.glsl).
struct ShadowLayerGpu {
    glm::vec4 originVoxel;
    glm::vec4 params;
};
struct ShadowBlockGpu {
    ShadowLayerGpu layers[kCloudLayerCount];
    glm::vec4 info;
};
} // namespace

void CloudSettings::applyWeather(CloudWeather w) {
    if (w == CloudWeather::Custom) return;
    enabled = true;
    stratus.enabled = cumulus.enabled = cirrus.enabled = storm.enabled = false;
    stratus.density = 0.03f;
    cumulus.density = 0.06f;
    shadowStrength = 0.85f;
    switch (w) {
    case CloudWeather::Clear:
        cirrus.enabled = true;
        cirrus.coverage = 0.35f;
        break;
    case CloudWeather::Fair:
        cumulus.enabled = cirrus.enabled = true;
        cumulus.coverage = 0.35f;
        cirrus.coverage = 0.5f;
        break;
    case CloudWeather::Cloudy:
        stratus.enabled = cumulus.enabled = true;
        stratus.coverage = 0.5f;
        cumulus.coverage = 0.55f;
        break;
    case CloudWeather::Overcast:
        stratus.enabled = cumulus.enabled = true;
        stratus.coverage = 0.95f;
        stratus.density = 0.05f;
        cumulus.coverage = 0.4f;
        shadowStrength = 0.95f;
        break;
    case CloudWeather::Thunderstorm:
        storm.enabled = cumulus.enabled = cirrus.enabled = true;
        storm.coverage = 0.8f;
        cumulus.coverage = 0.45f;
        cirrus.coverage = 0.45f;
        shadowStrength = 0.95f;
        break;
    default: break;
    }
}

CloudRenderer::CloudRenderer(const std::string& shaderDir)
    : m_genShader(Shader::compute(shaderDir + "/clouds_gen.comp")),
      m_brickShader(Shader::compute(shaderDir + "/clouds_bricks.comp")),
      m_lightShader(Shader::compute(shaderDir + "/clouds_light.comp")),
      m_marchShader(shaderDir + "/fullscreen.vert", shaderDir + "/clouds.frag"),
      m_upsampleShader(shaderDir + "/fullscreen.vert", shaderDir + "/clouds_upsample.frag") {
    glCreateVertexArrays(1, &m_vao);
    glCreateQueries(GL_TIME_ELAPSED, 3, m_queries);
    glCreateBuffers(1, &m_shadowUbo);
    glNamedBufferStorage(m_shadowUbo, sizeof(ShadowBlockGpu), nullptr, GL_DYNAMIC_STORAGE_BIT);

    auto make3D = [](unsigned& tex, GLenum fmt, glm::ivec3 size, GLenum filter, bool repeat) {
        glCreateTextures(GL_TEXTURE_3D, 1, &tex);
        glTextureStorage3D(tex, 1, fmt, size.x, size.y, size.z);
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE); // x
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);                      // y
        glTextureParameteri(tex, GL_TEXTURE_WRAP_R, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE); // z
    };
    for (int i = 0; i < kCloudLayerCount; ++i) {
        Layer& L = m_layers[i];
        const glm::ivec3 dims(kGridXZ[i], kGridY[i], kGridXZ[i]);
        make3D(L.density, GL_R8, dims, GL_NEAREST, false);
        make3D(L.light, GL_RG16F, dims, GL_LINEAR, kTiled[i]);
        make3D(L.bricks, GL_R8, (dims + kBrick - 1) / kBrick, GL_NEAREST, false);
    }
}

CloudRenderer::~CloudRenderer() {
    for (Layer& L : m_layers) {
        glDeleteTextures(1, &L.density);
        glDeleteTextures(1, &L.light);
        glDeleteTextures(1, &L.bricks);
    }
    glDeleteTextures(1, &m_color);
    glDeleteTextures(1, &m_depth);
    glDeleteFramebuffers(1, &m_fbo);
    glDeleteVertexArrays(1, &m_vao);
    glDeleteQueries(3, m_queries);
    glDeleteBuffers(1, &m_shadowUbo);
}

void CloudRenderer::reloadShaders() {
    for (Shader* s : {&m_genShader, &m_brickShader, &m_lightShader, &m_marchShader, &m_upsampleShader}) s->reload();
    for (Layer& L : m_layers) L.genValid = L.lightValid = false; // the generator may have changed
}

void CloudRenderer::update(float dt, const CloudSettings& s) {
    for (int i = 0; i < kCloudLayerCount; ++i) {
        if (!kTiled[i]) continue; // the storm stays where it was put
        const CloudLayerSettings& ls = s.layer(i);
        const float tile = float(kGridXZ[i]) * ls.voxelSize;
        glm::vec2& w = m_layers[i].windOffset;
        w += s.wind * ls.windScale * dt;
        w.x = std::fmod(w.x, tile);
        w.y = std::fmod(w.y, tile);
    }
}

glm::vec3 CloudRenderer::layerOrigin(int i, const CloudSettings& s) const {
    const CloudLayerSettings& ls = s.layer(i);
    if (!kTiled[i]) {
        const glm::vec2 c = s.stormCenter - glm::vec2(0.5f * float(kGridXZ[i]) * ls.voxelSize);
        return {c.x, ls.baseHeight, c.y};
    }
    const glm::vec2 w = m_layers[i].windOffset;
    return {w.x, ls.baseHeight, w.y};
}

void CloudRenderer::prepare(const VoxelRenderSettings& lighting, const CloudSettings& s) {
    const bool ready = m_genShader.valid() && m_brickShader.valid() && m_lightShader.valid();
    const glm::vec3 sun = glm::normalize(lighting.sunDirection);
    ShadowBlockGpu block{};

    for (int i = 0; i < kCloudLayerCount && ready && s.enabled; ++i) {
        const CloudLayerSettings& ls = s.layer(i);
        Layer& L = m_layers[i];
        if (!ls.enabled) continue;
        const glm::ivec3 dims(kGridXZ[i], kGridY[i], kGridXZ[i]);
        const glm::ivec3 bricks = (dims + kBrick - 1) / kBrick;
        const unsigned seed = unsigned(std::max(ls.seed, 0.0f));
        auto setDims = [&](Shader& sh) { glUniform3i(glGetUniformLocation(sh.id(), "uDims"), dims.x, dims.y, dims.z); };
        if (!L.genValid || ls.coverage != L.genCoverage || float(seed) != L.genSeed) {
            m_genShader.bind();
            m_genShader.set("uType", i);
            setDims(m_genShader);
            m_genShader.set("uCoverage", ls.coverage);
            glUniform1ui(glGetUniformLocation(m_genShader.id(), "uSeed"), seed);
            glBindImageTexture(0, L.density, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R8);
            glDispatchCompute((dims.x + 7) / 8, (dims.y + 3) / 4, (dims.z + 7) / 8);
            glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

            m_brickShader.bind();
            setDims(m_brickShader);
            m_brickShader.set("uDensity", 0);
            glBindTextureUnit(0, L.density);
            glBindImageTexture(0, L.bricks, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R8);
            glDispatchCompute((bricks.x + 3) / 4, (bricks.y + 3) / 4, (bricks.z + 3) / 4);
            glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

            L.genValid = true;
            L.genCoverage = ls.coverage;
            L.genSeed = float(seed);
            L.lightValid = false;
        }
        if (!L.lightValid || glm::dot(sun, L.lightSun) < 0.99999f) {
            m_lightShader.bind();
            m_lightShader.set("uSunDir", sun);
            setDims(m_lightShader);
            m_lightShader.set("uTiled", kTiled[i] ? 1 : 0);
            m_lightShader.set("uDensity", 0);
            glBindTextureUnit(0, L.density);
            glBindImageTexture(0, L.light, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RG16F);
            glDispatchCompute((dims.x + 7) / 8, (dims.y + 3) / 4, (dims.z + 7) / 8);
            glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
            L.lightValid = true;
            L.lightSun = sun;
        }
        block.layers[i].originVoxel = glm::vec4(layerOrigin(i, s), ls.voxelSize);
        block.layers[i].params = glm::vec4(ls.density, float(dims.y), kTiled[i] ? 1.0f : 2.0f, float(dims.x));
    }

    // Cloud shadows for lighting.glsl (zeros = no shadows).
    block.info.x = (s.enabled && s.shadows && ready) ? s.shadowStrength : 0.0f;
    glNamedBufferSubData(m_shadowUbo, 0, sizeof(block), &block);
    glBindBufferBase(GL_UNIFORM_BUFFER, kShadowBlockBinding, m_shadowUbo);
    for (int i = 0; i < kCloudLayerCount; ++i) glBindTextureUnit(kShadowTextureUnit + i, m_layers[i].light);
}

void CloudRenderer::ensureTargets(glm::ivec2 size) {
    if (size == m_size && m_fbo) return;
    glDeleteTextures(1, &m_color);
    glDeleteTextures(1, &m_depth);
    glDeleteFramebuffers(1, &m_fbo);
    m_size = size;
    auto make = [&](unsigned& tex, GLenum fmt) {
        glCreateTextures(GL_TEXTURE_2D, 1, &tex);
        glTextureStorage2D(tex, 1, fmt, size.x, size.y);
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    make(m_color, GL_RGBA16F);
    make(m_depth, GL_R32F);
    glCreateFramebuffers(1, &m_fbo);
    glNamedFramebufferTexture(m_fbo, GL_COLOR_ATTACHMENT0, m_color, 0);
    glNamedFramebufferTexture(m_fbo, GL_COLOR_ATTACHMENT1, m_depth, 0);
    const GLenum bufs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glNamedFramebufferDrawBuffers(m_fbo, 2, bufs);
}

void CloudRenderer::render(const Camera& camera, float aspect, const VoxelRenderSettings& ls, const CloudSettings& s,
                           unsigned sceneDepth, glm::ivec2 screenSize) {
    bool any = false;
    for (int i = 0; i < kCloudLayerCount; ++i) any |= s.layer(i).enabled && m_layers[i].genValid;
    if (!s.enabled || !any || !m_marchShader.valid() || !m_upsampleShader.valid() || screenSize.x <= 0 ||
        screenSize.y <= 0)
        return;

    // GPU timer: read the slot from 3 frames ago (never stalls), then reuse it.
    const int slot = m_querySlot;
    m_querySlot = (m_querySlot + 1) % 3;
    if (m_queryUsed[slot]) {
        GLint ready = 0;
        glGetQueryObjectiv(m_queries[slot], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (ready) {
            GLuint64 ns = 0;
            glGetQueryObjectui64v(m_queries[slot], GL_QUERY_RESULT, &ns);
            m_gpuMs = float(double(ns) / 1e6);
        }
        m_queryUsed[slot] = false;
    }
    if (m_timerOn) { glBeginQuery(GL_TIME_ELAPSED, m_queries[slot]); m_queryUsed[slot] = true; }

    const int div = std::clamp(s.resolutionDiv, 1, 8);
    const glm::ivec2 low = (screenSize + div - 1) / div;
    ensureTargets(low);

    GLint prevFbo = 0, prevViewport[4];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    const GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND), cull = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);

    // Camera-relative (rotation only): unprojecting with the full view matrix loses the ray's
    // direction to float precision a few km from the origin, and the clouds shake as the camera moves.
    const glm::mat4 invViewProj = glm::inverse(camera.projection(aspect) * glm::mat4(glm::mat3(camera.view())));
    const glm::vec3 sun = glm::normalize(ls.sunDirection);
    auto setLighting = [&](Shader& sh) {
        sh.set("uSunDir", sun);
        sh.set("uSunColor", ls.sunColor);
        sh.set("uSkyColor", ls.skyColor);
        sh.set("uHorizonColor", ls.horizonColor);
        sh.set("uGroundColor", ls.groundBounceColor);
        sh.set("uCameraPos", camera.position);
        sh.set("uFogDensity", ls.fogDensity);
        sh.set("uFogFalloff", ls.fogHeightFalloff);
        sh.set("uExposure", ls.exposure);
        sh.set("uInvViewProj", invViewProj);
    };
    glBindVertexArray(m_vao);

    // 1. Raymarch at low resolution. Units: 0 scene depth, 1-4 density, 5-8 light, 9-12 bricks.
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    glViewport(0, 0, low.x, low.y);
    glDisable(GL_BLEND);
    m_marchShader.bind();
    setLighting(m_marchShader);
    m_marchShader.set("uSceneDepth", 0);
    glBindTextureUnit(0, sceneDepth);
    for (int i = 0; i < kCloudLayerCount; ++i) {
        const CloudLayerSettings& L = s.layer(i);
        const std::string n = std::to_string(i), idx = "[" + n + "]";
        m_marchShader.set("uDensity" + n, 1 + i);
        m_marchShader.set("uLight" + n, 5 + i);
        m_marchShader.set("uBricks" + n, 9 + i);
        glBindTextureUnit(1 + i, m_layers[i].density);
        glBindTextureUnit(5 + i, m_layers[i].light);
        glBindTextureUnit(9 + i, m_layers[i].bricks);
        m_marchShader.set("uLayerOrigin" + idx, layerOrigin(i, s));
        m_marchShader.set("uLayerVoxel" + idx, L.voxelSize);
        m_marchShader.set("uLayerSigma" + idx, L.density);
        m_marchShader.set("uLayerY" + idx, kGridY[i]);
        m_marchShader.set("uLayerXZ" + idx, kGridXZ[i]);
        m_marchShader.set("uLayerTiled" + idx, kTiled[i] ? 1 : 0);
        m_marchShader.set("uLayerOn" + idx, (L.enabled && m_layers[i].genValid) ? 1 : 0);
    }
    m_marchShader.set("uMaxDist", s.maxDistance);
    m_marchShader.set("uAmbient", s.ambient);
    m_marchShader.set("uSilver", s.silverLining);
    m_marchShader.set("uFaceShading", s.faceShading ? 1 : 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // 2. Upsample and blend over the frame: dst * transmittance + cloud light.
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_SRC_ALPHA);
    m_upsampleShader.bind();
    setLighting(m_upsampleShader);
    m_upsampleShader.set("uCloudColor", 1);
    m_upsampleShader.set("uCloudDist", 2);
    m_upsampleShader.set("uSceneDepth", 0);
    m_upsampleShader.set("uLowSize", glm::vec2(low));
    glBindTextureUnit(1, m_color);
    glBindTextureUnit(2, m_depth);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (!blend) glDisable(GL_BLEND);
    if (depthTest) glEnable(GL_DEPTH_TEST);
    if (cull) glEnable(GL_CULL_FACE);
    glDepthMask(GL_TRUE);
    if (m_timerOn) glEndQuery(GL_TIME_ELAPSED);
}

} // namespace voxel
