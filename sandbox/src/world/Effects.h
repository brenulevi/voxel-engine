#pragma once
#include "voxel/render/VoxelRenderer.h"
#include "voxel/world/Particles.h"
#include "voxel/world/Scene.h"
#include "voxel/world/TerrainMap.h"
#include <unordered_map>
#include <glm/glm.hpp>

namespace game {
using namespace voxel;

// Where the game throws voxel particles: splashes when things hit the water, spray under a plane
// skimming the sea, spray blown off wave crests, fire and smoke from blasts. All of them are small
// lit cubes in the engine's ParticleSystem.
struct EffectSettings {
    bool splashes = true;
    float splashScale = 1.0f;      // particles per splash
    bool planeSpray = true;
    float sprayHeight = 25.0f;     // m above the water: the plane kicks up spray below this
    bool crestSpray = true;
    float crestSprayRate = 60.0f;  // spray puffs per second around the camera, on the highest crests
    float crestSprayRadius = 120.0f;
    bool blastFire = true;
};

class Effects {
public:
    // Once a frame. map may be null (no terrain); plane may be null.
    void update(float dt, ParticleSystem& particles, Scene& scene, const TerrainMap* map,
                const VoxelRenderSettings::Waves& waves, glm::vec3 camera, const VoxelObject* plane);

    // A blast at `at`: fire and smoke on land, a water column if it's in or just above water.
    void blast(ParticleSystem& particles, const TerrainMap* map, glm::vec3 at, float radius);
    // Something hit the water at `at` going down at `speed` m/s; size ~ its width (m).
    void splash(ParticleSystem& particles, glm::vec3 at, float speed, float size);

    // Floor for particles: ground or water surface, whichever is higher.
    static float floorAt(const TerrainMap* map, float x, float z);

    EffectSettings settings;

private:
    float random();
    float sym() { return random() * 2.0f - 1.0f; }
    std::unordered_map<const VoxelObject*, float> m_aboveWater; // object -> last height of its center above the water
    float m_sprayAccum = 0.0f, m_crestAccum = 0.0f;
    uint32_t m_rng = 0x6C8E9CF5u;
};

} // namespace game
