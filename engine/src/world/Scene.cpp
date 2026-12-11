#include "voxel/world/Scene.h"
#include "voxel/core/Log.h"
#include <algorithm>
#include <chrono>
#include <limits>

namespace voxel {

Scene::Scene() = default;

Scene::~Scene() { clear(); }

VoxelObject& Scene::add(VoxelObject&& object, BodyType type, glm::vec3 lin, glm::vec3 ang) {
    return add(std::move(object), type, lin, ang, nullptr);
}

VoxelObject& Scene::add(VoxelObject&& object, BodyType type, const VoxelShapeRef& shape) {
    return add(std::move(object), type, glm::vec3(0.0f), glm::vec3(0.0f), shape);
}

VoxelObject& Scene::add(VoxelObject&& object, BodyType type, glm::vec3 lin, glm::vec3 ang, const VoxelShapeRef& shape) {
    using Clock = std::chrono::steady_clock;
    auto obj = std::make_unique<VoxelObject>(std::move(object));
    obj->dynamic = type != BodyType::Static;
    obj->kinematic = type == BodyType::Kinematic;
    obj->prevPosition = obj->position;
    obj->prevRotation = obj->rotation;
    const auto t0 = Clock::now();
    // The first call labels every chunk; when it was done ahead, nothing is left dirty and this is free.
    obj->connectivity.rebuild(*obj, obj->takeCollisionDirtyChunks());
    const auto t1 = Clock::now();
    obj->physicsBody = m_physics.createVoxelBody(*obj, type, lin, ang, shape);
    m_stats.lastAddConnectivityMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
    m_stats.lastAddBodyMs = std::chrono::duration<float, std::milli>(Clock::now() - t1).count();
    m_objects.push_back(std::move(obj));
    return *m_objects.back();
}

void Scene::removeAt(size_t i) {
    m_physics.removeBody(m_objects[i]->physicsBody);
    m_objects.erase(m_objects.begin() + std::ptrdiff_t(i));
}

std::unique_ptr<VoxelObject> Scene::release(const VoxelObject* object, std::shared_ptr<void>* physicsShape) {
    for (size_t i = 0; i < m_objects.size(); ++i)
        if (m_objects[i].get() == object) {
            auto shape = m_physics.removeBody(m_objects[i]->physicsBody);
            if (physicsShape) *physicsShape = std::move(shape);
            std::unique_ptr<VoxelObject> out = std::move(m_objects[i]);
            out->physicsBody = kInvalidBody;
            m_objects.erase(m_objects.begin() + std::ptrdiff_t(i));
            return out;
        }
    return nullptr;
}

bool Scene::remove(const VoxelObject* object) {
    for (size_t i = 0; i < m_objects.size(); ++i)
        if (m_objects[i].get() == object) {
            removeAt(i);
            return true;
        }
    return false;
}

bool Scene::contains(const VoxelObject* object) const {
    for (const auto& o : m_objects)
        if (o.get() == object) return true;
    return false;
}

void Scene::clear() {
    for (auto& o : m_objects) m_physics.removeBody(o->physicsBody);
    m_objects.clear();
}

void Scene::fixedUpdate(float dt) {
    processChanges();

    for (auto& o : m_objects) {
        o->prevPosition = o->position;
        o->prevRotation = o->rotation;
    }
    m_physics.step(dt);
    for (auto& o : m_objects)
        if (o->dynamic && o->physicsBody != kInvalidBody) m_physics.getTransform(o->physicsBody, o->position, o->rotation);

    // Anything that fell out of the world is gone.
    for (size_t i = m_objects.size(); i-- > 0;)
        if (m_objects[i]->position.y < -100.0f) removeAt(i);
}

void Scene::moveKinematic(VoxelObject& o, glm::vec3 position, glm::quat rotation, float dt) {
    if (o.kinematic && o.physicsBody != kInvalidBody) m_physics.moveKinematic(o.physicsBody, position, rotation, dt);
}

std::optional<SceneHit> Scene::raycast(glm::vec3 origin, glm::vec3 dir, float maxDistance, const VoxelObject* ignore) {
    std::optional<SceneHit> best;
    float bestDist = std::numeric_limits<float>::max();
    for (auto& o : m_objects)
        if (o.get() == ignore) continue;
        else if (auto h = o->raycast(origin, dir, maxDistance); h && h->distance < bestDist) {
            bestDist = h->distance;
            best = SceneHit{o.get(), *h};
        }
    return best;
}

int Scene::explode(glm::vec3 center, float radius, float strength) {
    int removed = 0;
    std::vector<VoxelObject::RemovedVoxel> gone;
    for (auto& o : m_objects) {
        gone.clear();
        removed += o->carveSphere(center, radius, strength, particles ? &gone : nullptr);
        if (particles && !gone.empty()) emitDebris(*o, gone, center, radius);
    }
    processChanges(); // split now so the new pieces get pushed by the blast too

    const float reach = radius * 2.0f;
    for (auto& o : m_objects) {
        if (!o->dynamic || o->kinematic || o->physicsBody == kInvalidBody) continue;
        glm::vec3 com = m_physics.centerOfMass(o->physicsBody);
        glm::vec3 d = com - center;
        float dist = glm::length(d);
        if (dist > reach + glm::length(o->worldSize()) * 0.5f) continue;
        float falloff = glm::clamp(1.0f - dist / reach, 0.15f, 1.0f);
        glm::vec3 dir = dist > 1e-3f ? d / dist : glm::vec3(0, 1, 0);
        float mass = m_physics.mass(o->physicsBody);
        m_physics.addImpulse(o->physicsBody, dir * destruction.explosionImpulse * falloff * mass);
    }
    return removed;
}

namespace {
glm::vec3 linearColor(glm::u8vec4 c) { return glm::pow(glm::vec3(c) / 255.0f, glm::vec3(2.2f)); }
}

void Scene::emitDebris(const VoxelObject& o, const std::vector<VoxelObject::RemovedVoxel>& gone, glm::vec3 center, float radius) {
    const int budget = destruction.debrisParticles;
    if (budget <= 0) return;
    const glm::mat4 toWorld = o.localToWorld();
    const Palette& pal = o.palette();
    // Every n-th voxel, bigger cubes when thinned out, so the volume thrown out looks about right.
    const size_t step = std::max<size_t>(1, (gone.size() + size_t(budget) - 1) / size_t(budget));
    const float size = o.voxelSize() * std::min(3.0f, std::cbrt(float(step)));
    uint32_t h = 0x9E3779B9u ^ uint32_t(gone.size());
    auto rnd = [&] { h ^= h << 13; h ^= h >> 17; h ^= h << 5; return float(h & 0xFFFF) / 65535.0f; };
    for (size_t i = 0; i < gone.size(); i += step) {
        const auto& g = gone[i];
        if (isFluid(pal.materials[g.palette])) continue;
        VoxelParticle p;
        p.position = glm::vec3(toWorld * glm::vec4(glm::vec3(g.cell) + 0.5f, 1.0f));
        glm::vec3 d = p.position - center;
        const float dist = glm::length(d);
        d = dist > 1e-3f ? d / dist : glm::vec3(0, 1, 0);
        d = glm::normalize(d + glm::vec3(rnd() - 0.5f, rnd() * 0.8f + 0.2f, rnd() - 0.5f));
        const float speed = destruction.debrisSpeed * (1.5f - 0.7f * std::min(dist / std::max(radius, 1e-3f), 1.0f)) * (0.4f + 0.8f * rnd());
        p.velocity = d * speed;
        p.size = size * (0.7f + 0.6f * rnd());
        p.color = linearColor(pal.colors[g.palette]) * (0.9f + 0.2f * rnd());
        p.life = 1.5f + 2.0f * rnd();
        p.drag = 0.4f;
        p.endSize = 0.3f;
        p.bounce = 0.25f;
        particles->emit(p);
    }
}

void Scene::processChanges() {
    std::vector<Piece> spawned;
    for (size_t i = m_objects.size(); i-- > 0;) {
        VoxelObject& o = *m_objects[i];
        if (!o.collisionDirty()) continue;

        auto t0 = std::chrono::steady_clock::now();
        std::vector<int> dirty = o.takeCollisionDirtyChunks();
        o.connectivity.rebuild(o, dirty);
        splitIslands(i, spawned);
        // Removing loose islands dirtied more chunks; relabel those too.
        std::vector<int> more = o.takeCollisionDirtyChunks();
        if (!more.empty()) {
            o.connectivity.rebuild(o, more);
            dirty.insert(dirty.end(), more.begin(), more.end());
        }
        m_stats.lastSplitMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

        if (o.solidCount() == 0) {
            removeAt(i);
            continue;
        }
        if (o.physicsBody != kInvalidBody) m_physics.updateVoxelShape(o.physicsBody, o, dirty);
        else o.physicsBody = m_physics.createVoxelBody(o, o.kinematic ? BodyType::Kinematic : o.dynamic ? BodyType::Dynamic : BodyType::Static);
    }

    for (auto& p : spawned) add(std::move(*p.object), BodyType::Dynamic, p.linearVelocity, p.angularVelocity);
}

void Scene::splitIslands(size_t index, std::vector<Piece>& spawned) {
    VoxelObject& o = *m_objects[index];
    m_stats.lastSplitPieces = 0;
    m_stats.lastDustVoxels = 0;
    m_dustThisSplit = 0;
    const auto islands = o.connectivity.islands(o);

    if (islands.empty()) return;
    if (islands.size() == 1 && (o.dynamic || islands[0].anchored)) return;

    // Decide which islands stay in this object.
    std::vector<bool> keep(islands.size(), false);
    bool anyAnchored = false;
    if (!o.dynamic)
        for (size_t i = 0; i < islands.size(); ++i)
            if (islands[i].anchored) keep[i] = anyAnchored = true;
    if (o.dynamic || !anyAnchored) {
        // Keep the largest. A static object that lost its anchor keeps its largest piece static;
        // this keeps floating level geometry (bridges, roofs placed in the air) stable.
        size_t largest = 0;
        for (size_t i = 1; i < islands.size(); ++i)
            if (islands[i].count > islands[largest].count) largest = i;
        keep[largest] = true;
    }

    const glm::mat4 toWorld = o.localToWorld();
    for (size_t i = 0; i < islands.size(); ++i) {
        if (keep[i]) continue;
        const auto& isl = islands[i];
        const glm::ivec3 pmin = isl.min, pdims = isl.max - isl.min + 1;

        std::unique_ptr<VoxelObject> piece;
        if (int(isl.count) >= destruction.minDebrisVoxels) {
            piece = std::make_unique<VoxelObject>(pdims, o.voxelSize());
            piece->name = o.name.substr(0, o.name.find(" piece")) + " piece";
            piece->setPalette(o.palette());
        }
        uint8_t dustColor = 1;
        // Move the island's voxels, chunk part by chunk part.
        for (auto [chunk, comp] : isl.parts) {
            const glm::ivec3 base = o.chunkMin(chunk), size = o.chunkMax(chunk) - base;
            for (int z = 0; z < size.z; ++z)
                for (int y = 0; y < size.y; ++y)
                    for (int x = 0; x < size.x; ++x) {
                        if (o.connectivity.label(chunk, {x, y, z}) != comp) continue;
                        glm::ivec3 g = base + glm::ivec3(x, y, z);
                        if (piece) piece->set(g - pmin, o.get(g));
                        else if (o.get(g)) dustColor = o.get(g);
                        o.set(g, 0);
                    }
        }
        if (!piece) {
            m_stats.lastDustVoxels += int(isl.count);
            if (particles && destruction.dustParticles > 0) {
                // The island's voxels fall as particles (its bounding box center, in its colors).
                VoxelParticle p;
                const glm::vec3 c = glm::vec3(toWorld * glm::vec4(glm::vec3(pmin) + glm::vec3(pdims) * 0.5f, 1.0f));
                const uint8_t v = dustColor;
                p.position = c;
                p.size = o.voxelSize() * std::min(2.0f, std::cbrt(float(isl.count)));
                p.color = linearColor(o.palette().colors[v]);
                p.velocity = glm::vec3(0.0f, 1.0f, 0.0f);
                p.life = 2.0f;
                p.endSize = 0.4f;
                p.bounce = 0.2f;
                if (m_dustThisSplit++ < destruction.dustParticles) particles->emit(p);
            }
            continue;
        }

        // Place the piece exactly where its voxels were in the parent.
        glm::vec3 localCenter = glm::vec3(pmin) + glm::vec3(pdims) * 0.5f;
        piece->position = glm::vec3(toWorld * glm::vec4(localCenter, 1.0f));
        piece->rotation = o.rotation;
        // Inherit the parent's motion.
        glm::vec3 lin(0.0f), ang(0.0f);
        if (o.dynamic && o.physicsBody != kInvalidBody) {
            lin = m_physics.pointVelocity(o.physicsBody, piece->position);
            ang = m_physics.angularVelocity(o.physicsBody);
        }
        spawned.push_back({std::move(piece), lin, ang});
        ++m_stats.lastSplitPieces;
    }
}

} // namespace voxel
