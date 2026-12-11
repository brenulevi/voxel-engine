#include "voxel/render/LensFlare.h"
#include "voxel/render/Camera.h"
#include "voxel/render/VoxelRenderer.h"
#include <glad/gl.h>
#include <algorithm>
#include <cmath>

namespace voxel {

namespace {
constexpr int kElementBinding = 3; // SSBO, shared with the other overlay passes (rebound each draw)
// Texture units 24-27 hold the cloud shadows for the whole frame: stay below them.
constexpr int kDepthUnit = 20, kCloudUnit = 21, kVisUnit = 22;
constexpr int kGlareShape = 7; // internal: the veiling glare, a full-screen quad

float smoothstep01(float e0, float e1, float x) {
    float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

std::vector<FlareElement> LensFlareSettings::defaultElements() {
    using E = FlareElement;
    return {
        {E::Glow, 0.0f, 0.22f, {1.0f, 0.95f, 0.85f}, 0.35f, 6, 0.3f},
        {E::Starburst, 0.0f, 0.30f, {1.0f, 0.97f, 0.9f}, 0.25f, 6, 0.3f},
        {E::Streak, 0.0f, 0.55f, {0.75f, 0.85f, 1.0f}, 0.12f, 6, 0.3f},
        {E::Halo, 0.0f, 0.42f, {1.0f, 1.0f, 1.0f}, 0.035f, 6, 0.12f},
        {E::Polygon, 0.25f, 0.035f, {0.9f, 1.0f, 0.75f}, 0.06f, 6, 0.25f},
        {E::Disc, 0.42f, 0.02f, {0.6f, 0.8f, 1.0f}, 0.09f, 6, 0.4f},
        {E::Polygon, 0.62f, 0.07f, {0.55f, 0.7f, 1.0f}, 0.045f, 6, 0.2f},
        {E::Ring, 0.75f, 0.11f, {0.8f, 0.6f, 1.0f}, 0.035f, 6, 0.12f},
        {E::Disc, 0.88f, 0.045f, {1.0f, 0.75f, 0.45f}, 0.06f, 6, 0.5f},
        {E::Polygon, 1.1f, 0.13f, {0.5f, 1.0f, 0.7f}, 0.03f, 6, 0.15f},
        {E::Disc, 1.35f, 0.08f, {0.7f, 0.7f, 1.0f}, 0.035f, 6, 0.6f},
    };
}

LensFlareRenderer::LensFlareRenderer(const std::string& dir)
    : m_visShader(dir + "/fullscreen.vert", dir + "/flare_visibility.frag"),
      m_flareShader(dir + "/flare.vert", dir + "/flare.frag") {
    glCreateVertexArrays(1, &m_vao);
    glCreateTextures(GL_TEXTURE_2D, 1, &m_visTex);
    glTextureStorage2D(m_visTex, 1, GL_R16F, 1, 1);
    glCreateFramebuffers(1, &m_visFbo);
    glNamedFramebufferTexture(m_visFbo, GL_COLOR_ATTACHMENT0, m_visTex, 0);
}

LensFlareRenderer::~LensFlareRenderer() {
    if (m_visFbo) glDeleteFramebuffers(1, &m_visFbo);
    if (m_visTex) glDeleteTextures(1, &m_visTex);
    if (m_buffer) glDeleteBuffers(1, &m_buffer);
    if (m_vao) glDeleteVertexArrays(1, &m_vao);
}

void LensFlareRenderer::reloadShaders() {
    m_visShader.reload();
    m_flareShader.reload();
}

void LensFlareRenderer::render(const Camera& camera, float aspect, const VoxelRenderSettings& lighting,
                               const LensFlareSettings& st, unsigned sceneDepth, unsigned cloudTransmittance,
                               glm::ivec2 screenSize) {
    m_drawn = 0;
    const auto now = std::chrono::steady_clock::now();
    const float dt = m_visValid ? std::chrono::duration<float>(now - m_lastFrame).count() : 0.0f;
    m_lastFrame = now;
    if (!st.enabled || !m_visShader.valid() || !m_flareShader.valid() || screenSize.x <= 0 || screenSize.y <= 0) {
        m_visValid = false;
        return;
    }

    // Where the sun is on screen. The sun is a direction, so drop the camera's translation (also
    // keeps it precise far from the origin).
    const glm::vec3 sunDir = glm::normalize(lighting.sunDirection);
    const glm::mat4 relViewProj = camera.projection(aspect) * glm::mat4(glm::mat3(camera.view()));
    const glm::vec4 clip = relViewProj * glm::vec4(sunDir, 0.0f);
    if (clip.w <= 1e-4f) { m_visValid = false; return; } // behind the camera
    const glm::vec2 sunNdc = glm::vec2(clip) / clip.w;
    const float edge = std::max(std::abs(sunNdc.x), std::abs(sunNdc.y));
    const float edgeFade = 1.0f - smoothstep01(std::min(st.edgeFade, 0.99f), 1.15f, edge);
    const float horizonFade = smoothstep01(-0.04f, 0.02f, sunDir.y);
    const float lum = glm::dot(lighting.sunColor, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    const float k = st.intensity * edgeFade * horizonFade * std::max(lum, 0.0f) * lighting.exposure * 0.5f;
    if (k <= 1e-4f) { m_visValid = false; return; }

    GLint prevFbo = 0, viewport[4];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, viewport);
    const GLboolean blend = glIsEnabled(GL_BLEND), depthTest = glIsEnabled(GL_DEPTH_TEST), cull = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(m_vao);

    // 1. Visibility into a 1x1 texture, blended toward the new value (exponential smoothing).
    glBindFramebuffer(GL_FRAMEBUFFER, m_visFbo);
    glViewport(0, 0, 1, 1);
    const float a = m_visValid && st.responseTime > 0.0f ? 1.0f - std::exp(-dt / st.responseTime) : 1.0f;
    glEnable(GL_BLEND);
    glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
    glBlendColor(0.0f, 0.0f, 0.0f, a);
    m_visShader.bind();
    m_visShader.set("uSunUv", sunNdc * 0.5f + 0.5f);
    m_visShader.set("uRadius", glm::vec2(st.occlusionRadius / aspect, st.occlusionRadius));
    m_visShader.set("uDepth", kDepthUnit);
    m_visShader.set("uClouds", kCloudUnit);
    m_visShader.set("uHasClouds", cloudTransmittance ? 1 : 0);
    glBindTextureUnit(kDepthUnit, sceneDepth);
    if (cloudTransmittance) glBindTextureUnit(kCloudUnit, cloudTransmittance);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    m_visValid = true;

    // 2. The elements, additive over the frame.
    const glm::vec3 hue = lighting.sunColor / std::max({lighting.sunColor.r, lighting.sunColor.g, lighting.sunColor.b, 1e-4f});
    m_upload.clear();
    for (const FlareElement& e : st.elements) {
        if (e.intensity <= 0.0f || e.size <= 0.0f) continue;
        GpuElement g;
        const glm::vec2 c = glm::mix(sunNdc, -sunNdc, e.position);
        glm::vec2 half(2.0f * e.size / aspect, 2.0f * e.size);
        if (e.shape == FlareElement::Streak) half.y *= 0.06f; // long and thin
        g.centerHalf = glm::vec4(c, half);
        g.color = glm::vec4(e.color * hue, e.intensity * k);
        g.params = glm::vec4(float(e.shape), float(std::max(e.sides, 2)), std::clamp(e.softness, 0.01f, 1.0f), 0.0f);
        m_upload.push_back(g);
    }
    if (st.glare > 0.0f) {
        GpuElement g;
        g.centerHalf = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
        g.color = glm::vec4(hue, st.glare * k * std::exp(-st.glareFalloff * glm::length(sunNdc)));
        g.params = glm::vec4(float(kGlareShape), 0.0f, 0.0f, 0.0f);
        m_upload.push_back(g);
    }
    if (!m_upload.empty()) {
        if (m_upload.size() > m_capacity) {
            if (m_buffer) glDeleteBuffers(1, &m_buffer);
            m_capacity = std::max<size_t>(m_upload.size(), 32);
            glCreateBuffers(1, &m_buffer);
            glNamedBufferStorage(m_buffer, GLsizeiptr(m_capacity * sizeof(GpuElement)), nullptr, GL_DYNAMIC_STORAGE_BIT);
        }
        glNamedBufferSubData(m_buffer, 0, GLsizeiptr(m_upload.size() * sizeof(GpuElement)), m_upload.data());

        glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glBlendFunc(GL_ONE, GL_ONE);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kElementBinding, m_buffer);
        glBindTextureUnit(kVisUnit, m_visTex);
        m_flareShader.bind();
        m_flareShader.set("uVisibility", kVisUnit);
        m_flareShader.set("uChromatic", st.chromatic);
        m_flareShader.set("uAspect", aspect);
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6, GLsizei(m_upload.size()));
        m_drawn = int(m_upload.size());
    }

    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (!blend) glDisable(GL_BLEND);
    if (depthTest) glEnable(GL_DEPTH_TEST);
    if (cull) glEnable(GL_CULL_FACE);
    glDepthMask(GL_TRUE);
}

} // namespace voxel
