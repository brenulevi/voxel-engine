#include "world/Effects.h"
#include <algorithm>
#include <cmath>

namespace game {

namespace {
// Linear colors.
const glm::vec3 kSpray{0.78f, 0.86f, 0.9f};
const glm::vec3 kFoam{0.92f, 0.95f, 0.97f};
const glm::vec3 kWaterDrop{0.35f, 0.6f, 0.7f};
const glm::vec3 kFire{1.0f, 0.42f, 0.08f};
const glm::vec3 kSmoke{0.16f, 0.15f, 0.14f};
} // namespace

float Effects::random() {
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return float(m_rng & 0xFFFFFFu) / float(0xFFFFFF);
}

float Effects::floorAt(const TerrainMap* map, float x, float z) {
    if (!map) return 0.0f;
    return std::max(map->height(x, z), map->waterLevel(x, z));
}

void Effects::splash(ParticleSystem& ps, glm::vec3 at, float speed, float size) {
    if (!settings.splashes) return;
    const float energy = std::clamp(speed / 10.0f, 0.2f, 4.0f) * std::clamp(size, 0.3f, 8.0f);
    const int drops = int(std::min(2500.0f, 120.0f * energy * settings.splashScale));
    // The column: drops thrown up and out. Each its own upward speed, so they fill a column from
    // the water up rather than flying as one cloud; the slower ones spread out wider.
    const float vMax = std::clamp(speed * 0.5f, 3.0f, 20.0f);
    for (int i = 0; i < drops; ++i) {
        const float r = random();
        const float a = random() * 6.2831853f;
        const float out = (0.3f + (1.0f - r) * 1.5f) * (0.5f + size * 0.4f) * (0.3f + random());
        VoxelParticle p;
        p.size = 0.07f + 0.09f * random() * random();
        p.position = at + glm::vec3(std::cos(a) * size * 0.35f * random(), 0.3f + random() * 0.3f, std::sin(a) * size * 0.35f * random());
        p.velocity = glm::vec3(std::cos(a) * out, vMax * (0.2f + 0.8f * std::sqrt(r)), std::sin(a) * out);
        p.color = (random() < 0.8f ? kSpray : kWaterDrop) * (0.92f + 0.16f * random());
        p.emissive = 0.3f; // white water scatters light through itself: never as dark as a solid
        p.life = 6.0f;
        p.drag = 0.25f + 0.5f * random(); // fine spray hangs in the air longer
        p.endSize = 0.5f;
        ps.emit(p);
    }
    // A ring of foam that spreads on the surface and fades.
    const int ring = int(std::min(600.0f, 40.0f * energy * settings.splashScale));
    for (int i = 0; i < ring; ++i) {
        const float a = random() * 6.2831853f;
        VoxelParticle p;
        p.size = 0.1f + 0.06f * random();
        p.position = at + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * size * 0.5f + glm::vec3(0, p.size * 0.5f + 0.02f, 0);
        p.velocity = glm::vec3(std::cos(a), 0.0f, std::sin(a)) * (1.0f + 2.0f * random()) * std::sqrt(energy);
        p.color = kFoam;
        p.emissive = 0.3f;
        p.gravity = 0.0f;
        p.drag = 1.2f;
        p.life = 2.5f + 2.0f * random();
        p.endSize = 0.0f;
        ps.emit(p);
    }
}

void Effects::blast(ParticleSystem& ps, const TerrainMap* map, glm::vec3 at, float radius) {
    const float water = map ? map->waterLevel(at.x, at.z) : TerrainMap::kNoWater;
    const float ground = map ? map->height(at.x, at.z) : -1e30f;
    if (water > ground && at.y < water + radius * 1.5f) {
        // In or just over water: a tall column of spray, no fire.
        splash(ps, glm::vec3(at.x, water, at.z), 25.0f + radius * 8.0f, radius * 2.0f);
        return;
    }
    if (!settings.blastFire) return;
    ParticleBurst fire;
    fire.count = int(150 * radius);
    fire.position = at;
    fire.positionSpread = glm::vec3(radius * 0.5f);
    fire.radialSpeed = 4.0f + radius * 2.0f;
    fire.velocitySpread = glm::vec3(1.0f);
    fire.color = kFire;
    fire.colorJitter = 0.3f;
    fire.size = 0.18f;
    fire.sizeSpread = 0.08f;
    fire.life = 0.7f;
    fire.lifeSpread = 0.3f;
    fire.gravity = -0.15f;
    fire.drag = 2.5f;
    fire.endSize = 0.0f;
    fire.emissive = 6.0f;
    ps.emit(fire);
    ParticleBurst smoke;
    smoke.count = int(120 * radius);
    smoke.position = at + glm::vec3(0, radius * 0.3f, 0);
    smoke.positionSpread = glm::vec3(radius * 0.6f);
    smoke.radialSpeed = 1.5f + radius;
    smoke.velocity = glm::vec3(0, 1.5f, 0);
    smoke.velocitySpread = glm::vec3(0.6f);
    smoke.color = kSmoke;
    smoke.colorJitter = 0.25f;
    smoke.size = 0.35f;
    smoke.sizeSpread = 0.15f;
    smoke.life = 5.0f;
    smoke.lifeSpread = 2.0f;
    smoke.gravity = -0.04f;
    smoke.drag = 0.8f;
    smoke.endSize = 2.2f; // puffs grow as they rise
    ps.emit(smoke);
}

void Effects::update(float dt, ParticleSystem& ps, Scene& scene, const TerrainMap* map,
                     const VoxelRenderSettings::Waves& waves, glm::vec3 camera, const VoxelObject* plane) {
    if (!map || !map->hasWater() || dt <= 0.0f) return;
    auto& physics = scene.physics();

    // Things falling into the water: dynamic objects whose center crosses the surface downward.
    std::unordered_map<const VoxelObject*, float> seen;
    for (const auto& up : scene.objects()) {
        const VoxelObject* o = up.get();
        if (!o->dynamic || o->physicsBody == kInvalidBody) continue;
        const glm::vec3 c = physics.centerOfMass(o->physicsBody);
        const float level = map->waterLevel(c.x, c.z);
        if (level <= map->height(c.x, c.z)) continue; // dry here
        const glm::vec3 size = o->worldSize();
        const float bottom = c.y - 0.5f * std::min(size.y, std::max(size.x, size.z));
        const float above = bottom - level;
        seen[o] = above;
        auto it = m_aboveWater.find(o);
        if (it != m_aboveWater.end() && it->second > 0.0f && above <= 0.0f) {
            const float vy = -physics.linearVelocity(o->physicsBody).y;
            if (vy > 1.0f) splash(ps, glm::vec3(c.x, level, c.z), vy + 0.3f * glm::length(physics.linearVelocity(o->physicsBody)),
                                  std::max(size.x, size.z));
        }
    }
    m_aboveWater.swap(seen);

    // Spray under an airplane skimming the water (downwash and prop wash on the surface).
    if (settings.planeSpray && plane && plane->physicsBody != kInvalidBody) {
        const glm::vec3 c = physics.centerOfMass(plane->physicsBody);
        const glm::vec3 v = physics.linearVelocity(plane->physicsBody);
        const float level = map->waterLevel(c.x, c.z);
        const float h = c.y - level;
        const float speed = glm::length(v);
        if (level > map->height(c.x, c.z) && h > 0.0f && h < settings.sprayHeight && speed > 10.0f) {
            const float k = 1.0f - h / settings.sprayHeight;
            m_sprayAccum += dt * k * speed * 60.0f;
            const glm::vec3 fwd = speed > 1e-3f ? v / speed : glm::vec3(0, 0, -1);
            const glm::vec3 side = glm::normalize(glm::cross(fwd, glm::vec3(0, 1, 0)) + glm::vec3(1e-4f));
            while (m_sprayAccum >= 1.0f) {
                m_sprayAccum -= 1.0f;
                VoxelParticle p;
                const float lateral = sym() * (2.0f + h * 0.4f);
                p.position = glm::vec3(c.x, level + 0.2f, c.z) - fwd * (random() * 6.0f) + side * lateral;
                p.velocity = glm::vec3(v.x, 0.0f, v.z) * 0.3f + side * (lateral * 1.2f) + glm::vec3(0, (3.0f + 9.0f * random()) * k, 0);
                p.size = 0.1f + 0.14f * random();
                p.color = random() < 0.7f ? kSpray : kFoam;
                p.emissive = 0.3f;
                p.life = 1.2f + random();
                p.drag = 1.5f;
                p.endSize = 0.4f;
                ps.emit(p);
            }
        }
    }

    // Spray blown off the highest wave crests near the camera (sea only: full-strength water).
    if (settings.crestSpray && waves.enabled && waves.amplitude > 0.05f) {
        m_crestAccum += dt * settings.crestSprayRate;
        const glm::vec2 dir = glm::length(waves.direction) > 1e-4f ? glm::normalize(waves.direction) : glm::vec2(1, 0);
        int tries = 0;
        while (m_crestAccum >= 1.0f && tries++ < 400) {
            const glm::vec2 xz = glm::vec2(camera.x, camera.z) + glm::vec2(sym(), sym()) * settings.crestSprayRadius;
            const float level = map->waterLevel(xz.x, xz.y);
            if (level < map->height(xz.x, xz.y) + 2.0f) continue; // dry or shallow
            if (level > 0.5f) continue; // lakes and rivers stay calm (above sea level)
            const float wh = waveHeight(waves, xz);
            if (wh < 0.9f) continue;
            m_crestAccum -= 1.0f;
            ParticleBurst b;
            b.count = 6 + int(random() * 8.0f);
            b.position = glm::vec3(xz.x, level + 0.15f, xz.y);
            b.positionSpread = glm::vec3(0.3f, 0.05f, 0.3f);
            b.velocity = glm::vec3(dir.x, 0.0f, dir.y) * 2.5f + glm::vec3(0, 1.8f, 0);
            b.velocitySpread = glm::vec3(0.8f, 0.8f, 0.8f);
            b.color = kFoam;
            b.emissive = 0.3f;
            b.size = 0.08f;
            b.sizeSpread = 0.03f;
            b.life = 1.2f;
            b.lifeSpread = 0.4f;
            b.drag = 0.8f;
            b.endSize = 0.3f;
            ps.emit(b);
        }
        if (tries >= 400) m_crestAccum = 0.0f;
    }
}

} // namespace game
