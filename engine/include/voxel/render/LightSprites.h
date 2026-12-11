#pragma once
#include "voxel/render/Shader.h"
#include <span>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace voxel {

class Camera;
struct VoxelRenderSettings;

// A light as seen from afar: the bright bulb itself, not the light it casts. The near-field light a
// lamp throws on things around it is a PointLight (clustered lighting, ~150 m); a LightSprite is the
// glowing dot you see from kilometers away (runway lights, city lights, a plane's navigation lights).
// Give a lamp both: the sprite at any distance, the PointLight for what it lights up close.
struct LightSprite {
    glm::vec3 position{0.0f};
    glm::vec3 color{1.0f, 0.9f, 0.75f}; // linear
    float intensity = 50.0f;            // brightness at 1 m, same units as PointLight::intensity
    float size = 0.3f;                  // bulb diameter (m): how big it looks up close
    // Directional lights (runway thresholds, navigation lights) are only seen from inside a cone
    // around `direction`; a zero direction shines everywhere. coneCos = cos(half angle).
    glm::vec3 direction{0.0f};
    float coneCos = 0.0f;
};

struct LightSpriteSettings {
    bool enabled = true;
    float intensityScale = 1.0f;
    // Lights are hard to see against a bright day: brightness is divided by 1 + daylightDim *
    // luminance(sunColor), so they glow at night and are faint dots by day.
    float daylightDim = 20.0f;
    // Fraction of the height fog's extinction applied to lights (haze hides lights less than it
    // hides hills: most of what fog does to a far hill is scatter sky light over it).
    float fogPenetration = 0.5f;
    float minPixelRadius = 0.7f; // a far light never gets smaller than this (no shimmer)
    float maxRadiance = 400.0f;  // clamp for the brightest pixel of a sprite
    bool bloom = true;
    float bloomStrength = 0.12f;
    float bloomRadius = 1.0f;   // spread of each upsample step
    float bloomFalloff = 0.6f;  // each coarser (wider) bloom level counts this much less
    // Lights nearer than this ignore the clouds (so a cloud behind them doesn't cover them),
    // farther ones are dimmed by the clouds in front of them. Faded over the last 25%.
    float nearSplit = 300.0f;
};

// Draws LightSprites as additive, distance-correct glowing dots with bloom. Over the frame the
// VoxelRenderer composited (LDR), tested against its depth. Call render() twice a frame after
// VoxelRenderer::render, kFar then kNear: far lights are dimmed by the clouds in front of them
// (cloudTransmittance), near ones are not (a cloud far behind a lamp mustn't hide it).
class LightSpriteRenderer {
public:
    enum Pass { kFar, kNear };
    static constexpr int kBloomLevels = 5;

    explicit LightSpriteRenderer(const std::string& shaderDir);
    ~LightSpriteRenderer();
    LightSpriteRenderer(const LightSpriteRenderer&) = delete;
    LightSpriteRenderer& operator=(const LightSpriteRenderer&) = delete;

    void reloadShaders();

    // sceneDepth: VoxelRenderer::depthTexture() (reversed Z, screen size). cloudTransmittance:
    // CloudRenderer::transmittanceTexture() (0 = no clouds). Draws into the bound framebuffer, which
    // must be screenSize.
    void render(Pass pass, std::span<const LightSprite> sprites, const Camera& camera, float aspect,
                const VoxelRenderSettings& lighting, const LightSpriteSettings& settings, unsigned sceneDepth,
                glm::ivec2 screenSize, unsigned cloudTransmittance = 0);

    int spritesDrawn() const { return m_drawn[0] + m_drawn[1]; } // last frame, both passes

private:
    void ensureTargets(glm::ivec2 size);

    struct GpuSprite {
        glm::vec4 posSize;        // xyz position, w bulb size
        glm::vec4 colorIntensity; // rgb, a intensity (already weighted for the pass)
        glm::vec4 dirCone;        // xyz direction (0 = all), w cos(half angle)
    };

    Shader m_spriteShader, m_downShader, m_upShader, m_compositeShader;
    unsigned m_vao = 0, m_buffer = 0;
    size_t m_capacity = 0;
    std::vector<GpuSprite> m_upload;
    glm::ivec2 m_size{0};
    unsigned m_glowFbo = 0, m_glowTex = 0;
    unsigned m_bloomTex[kBloomLevels] = {}, m_bloomFbo[kBloomLevels] = {};
    glm::ivec2 m_bloomSize[kBloomLevels]{};
    int m_levels = 0;
    int m_drawn[2] = {0, 0};
};

} // namespace voxel
