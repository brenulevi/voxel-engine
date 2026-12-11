#include "voxel/render/LightSprites.h"
#include "voxel/render/Camera.h"
#include "voxel/render/VoxelRenderer.h"
#include <glad/gl.h>
#include <algorithm>
#include <cmath>

namespace voxel {

namespace {
constexpr int kSpriteBinding = 3; // SSBO; 0-2 are the point light buffers, 7 the fragment counters
constexpr int kDepthUnit = 20, kGlowUnit = 21, kCloudUnit = 23;

float smoothstep01(float e0, float e1, float x) {
    float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

LightSpriteRenderer::LightSpriteRenderer(const std::string& dir)
    : m_spriteShader(dir + "/light_sprite.vert", dir + "/light_sprite.frag"),
      m_downShader(dir + "/fullscreen.vert", dir + "/bloom_down.frag"),
      m_upShader(dir + "/fullscreen.vert", dir + "/bloom_up.frag"),
      m_compositeShader(dir + "/fullscreen.vert", dir + "/light_glow_composite.frag") {
    glCreateVertexArrays(1, &m_vao);
}

LightSpriteRenderer::~LightSpriteRenderer() {
    ensureTargets({0, 0});
    if (m_buffer) glDeleteBuffers(1, &m_buffer);
    if (m_vao) glDeleteVertexArrays(1, &m_vao);
}

void LightSpriteRenderer::reloadShaders() {
    for (Shader* s : {&m_spriteShader, &m_downShader, &m_upShader, &m_compositeShader}) s->reload();
}

void LightSpriteRenderer::ensureTargets(glm::ivec2 size) {
    if (size == m_size) return;
    if (m_glowFbo) glDeleteFramebuffers(1, &m_glowFbo);
    if (m_glowTex) glDeleteTextures(1, &m_glowTex);
    for (int i = 0; i < m_levels; ++i) {
        glDeleteFramebuffers(1, &m_bloomFbo[i]);
        glDeleteTextures(1, &m_bloomTex[i]);
        m_bloomFbo[i] = m_bloomTex[i] = 0;
    }
    m_glowFbo = m_glowTex = 0;
    m_levels = 0;
    m_size = size;
    if (size.x <= 0 || size.y <= 0) return;

    auto makeTarget = [](glm::ivec2 s, unsigned& tex, unsigned& fbo) {
        glCreateTextures(GL_TEXTURE_2D, 1, &tex);
        glTextureStorage2D(tex, 1, GL_R11F_G11F_B10F, s.x, s.y);
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glCreateFramebuffers(1, &fbo);
        glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, tex, 0);
    };
    makeTarget(size, m_glowTex, m_glowFbo);
    glm::ivec2 s = size;
    for (int i = 0; i < kBloomLevels; ++i) {
        s = glm::max(s / 2, glm::ivec2(1));
        m_bloomSize[i] = s;
        makeTarget(s, m_bloomTex[i], m_bloomFbo[i]);
        m_levels = i + 1;
        if (s.x <= 2 || s.y <= 2) break;
    }
}

void LightSpriteRenderer::render(Pass pass, std::span<const LightSprite> sprites, const Camera& camera, float aspect,
                                 const VoxelRenderSettings& lighting, const LightSpriteSettings& st, unsigned sceneDepth,
                                 glm::ivec2 screenSize, unsigned cloudTransmittance) {
    m_drawn[pass] = 0;
    if (!st.enabled || sprites.empty() || !m_spriteShader.valid() || !m_compositeShader.valid()) return;

    // Weight each light for this pass: near lights go after the clouds, far ones before.
    const float split = std::max(st.nearSplit, 1.0f);
    const float lum = glm::dot(lighting.sunColor, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    const float scale = st.intensityScale / (1.0f + st.daylightDim * std::max(lum, 0.0f));
    m_upload.clear();
    for (const LightSprite& l : sprites) {
        const float d = glm::length(l.position - camera.position);
        const float nearW = 1.0f - smoothstep01(split * 0.75f, split, d);
        const float w = (pass == kNear ? nearW : 1.0f - nearW) * l.intensity * scale;
        if (w <= 0.0f) continue;
        GpuSprite g;
        g.posSize = glm::vec4(l.position, std::max(l.size, 0.01f));
        g.colorIntensity = glm::vec4(l.color, w);
        const float dl = glm::length(l.direction);
        g.dirCone = dl > 1e-4f ? glm::vec4(l.direction / dl, l.coneCos) : glm::vec4(0.0f, 0.0f, 0.0f, -2.0f);
        m_upload.push_back(g);
    }
    if (m_upload.empty()) return;
    m_drawn[pass] = int(m_upload.size());

    if (m_upload.size() > m_capacity) {
        if (m_buffer) glDeleteBuffers(1, &m_buffer);
        m_capacity = std::max<size_t>(m_upload.size() * 3 / 2, 256);
        glCreateBuffers(1, &m_buffer);
        glNamedBufferStorage(m_buffer, GLsizeiptr(m_capacity * sizeof(GpuSprite)), nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(m_buffer, 0, GLsizeiptr(m_upload.size() * sizeof(GpuSprite)), m_upload.data());

    GLint prevFbo = 0, viewport[4];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, viewport);
    ensureTargets(screenSize);

    const glm::mat4 view = camera.view(), proj = camera.projection(aspect);
    const glm::mat4 viewProj = proj * view;

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(m_vao);

    // 1. Sprites into the HDR glow buffer (additive).
    glBindFramebuffer(GL_FRAMEBUFFER, m_glowFbo);
    glViewport(0, 0, m_size.x, m_size.y);
    const float black[4] = {0, 0, 0, 0};
    glClearNamedFramebufferfv(m_glowFbo, GL_COLOR, 0, black);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSpriteBinding, m_buffer);
    glBindTextureUnit(kDepthUnit, sceneDepth);
    m_spriteShader.bind();
    m_spriteShader.set("uViewProj", viewProj);
    m_spriteShader.set("uInvViewProj", glm::inverse(viewProj));
    m_spriteShader.set("uCameraPos", camera.position);
    m_spriteShader.set("uScreenSize", glm::vec2(m_size));
    // Angle covered by one pixel (vertically, at the screen center), and its solid angle.
    const float pixelAngle = 2.0f * std::tan(camera.fovY * 0.5f) / float(m_size.y);
    m_spriteShader.set("uPixelAngle", pixelAngle);
    m_spriteShader.set("uMinRadius", std::max(st.minPixelRadius, 0.3f));
    m_spriteShader.set("uMaxRadiance", st.maxRadiance);
    m_spriteShader.set("uFogDensity", lighting.fogDensity * st.fogPenetration);
    m_spriteShader.set("uFogFalloff", lighting.fogHeightFalloff);
    m_spriteShader.set("uSceneDepth", kDepthUnit);
    const bool clouds = pass == kFar && cloudTransmittance != 0;
    m_spriteShader.set("uCloudT", kCloudUnit);
    m_spriteShader.set("uHasClouds", clouds ? 1 : 0);
    if (clouds) glBindTextureUnit(kCloudUnit, cloudTransmittance);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, GLsizei(m_upload.size()));
    glDisable(GL_BLEND);

    // 2. Bloom: downsample chain, then add each level back up into the one above it.
    const bool bloom = st.bloom && st.bloomStrength > 0.0f && m_downShader.valid() && m_upShader.valid() && m_levels > 0;
    if (bloom) {
        m_downShader.bind();
        m_downShader.set("uSource", kGlowUnit);
        for (int i = 0; i < m_levels; ++i) {
            glBindFramebuffer(GL_FRAMEBUFFER, m_bloomFbo[i]);
            glViewport(0, 0, m_bloomSize[i].x, m_bloomSize[i].y);
            glBindTextureUnit(kGlowUnit, i == 0 ? m_glowTex : m_bloomTex[i - 1]);
            m_downShader.set("uTexel", 1.0f / glm::vec2(i == 0 ? m_size : m_bloomSize[i - 1]));
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        m_upShader.bind();
        m_upShader.set("uSource", kGlowUnit);
        m_upShader.set("uRadius", st.bloomRadius);
        m_upShader.set("uWeight", st.bloomFalloff);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        for (int i = m_levels - 1; i > 0; --i) {
            glBindFramebuffer(GL_FRAMEBUFFER, m_bloomFbo[i - 1]);
            glViewport(0, 0, m_bloomSize[i - 1].x, m_bloomSize[i - 1].y);
            glBindTextureUnit(kGlowUnit, m_bloomTex[i]);
            m_upShader.set("uTexel", 1.0f / glm::vec2(m_bloomSize[i]));
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glDisable(GL_BLEND);
    }

    // 3. Glow + bloom, tone mapped, added over the frame.
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBindTextureUnit(kGlowUnit, m_glowTex);
    glBindTextureUnit(kGlowUnit + 1, bloom ? m_bloomTex[0] : m_glowTex);
    m_compositeShader.bind();
    m_compositeShader.set("uGlow", kGlowUnit);
    m_compositeShader.set("uBloom", kGlowUnit + 1);
    m_compositeShader.set("uBloomStrength", bloom ? st.bloomStrength : 0.0f);
    m_compositeShader.set("uExposure", lighting.exposure);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_BLEND);

    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
}

} // namespace voxel
