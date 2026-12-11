#pragma once
#include "voxel/physics/PhysicsWorld.h"
#include "voxel/world/VoxelObject.h"
#include "voxel/world/Particles.h"
#include <memory>
#include <optional>
#include <vector>

namespace voxel {

struct SceneHit {
    VoxelObject* object;
    VoxelHit hit;
};

struct DestructionSettings {
    int minDebrisVoxels = 8;          // loose islands smaller than this vanish as dust (particles, with Scene::particles)
    // With Scene::particles set: blasts throw out voxel particles in the colors of what broke.
    int debrisParticles = 1200;       // most particles per blast (one per removed voxel up to this)
    float debrisSpeed = 9.0f;         // m/s outward at the blast's edge, more near its center
    int dustParticles = 400;          // most particles from loose islands too small to keep
    float explosionImpulse = 12.0f;   // N*s per kg at the center, falls off to 15% at 2x radius
};

struct SceneStats {
    int lastSplitPieces = 0;
    int lastDustVoxels = 0;
    float lastSplitMs = 0.0f;
    float lastAddConnectivityMs = 0.0f; // add(): labelling the voxels (0 when done ahead, see add)
    float lastAddBodyMs = 0.0f;         // add(): shape (unless prebuilt) and body
};

// Owns the world's voxel objects and keeps them in sync with their physics bodies.
//
// Destruction model (Teardown-like): after voxels are removed, each changed object is
// flood-filled. For static objects, voxels connected to the bottom layer of the grid
// (the ground) stay put; everything else breaks off. For dynamic objects the largest
// piece stays and the rest break off. Pieces become new dynamic objects.
class Scene {
public:
    Scene();
    ~Scene();

    VoxelObject& add(VoxelObject&& object, BodyType type,
                     glm::vec3 linearVelocity = glm::vec3(0.0f), glm::vec3 angularVelocity = glm::vec3(0.0f));
    // With work done ahead on another thread: the object's connectivity already labelled (its
    // collision dirty chunks taken), and its shape from PhysicsWorld::buildVoxelShape.
    VoxelObject& add(VoxelObject&& object, BodyType type, const VoxelShapeRef& shape);
    void clear();
    // Removes one object (and its body). Returns false if it isn't in the scene (any more).
    bool remove(const VoxelObject* object);
    // Takes an object out of the scene without destroying it (its body is removed). physicsShape
    // receives the body's shape, to free later. Null if the object isn't in the scene.
    std::unique_ptr<VoxelObject> release(const VoxelObject* object, std::shared_ptr<void>* physicsShape = nullptr);
    bool contains(const VoxelObject* object) const;

    // Physics tick. Call from Application::onFixedUpdate.
    void fixedUpdate(float dt);
    // A kinematic object (BodyType::Kinematic) gets to this transform by the end of the next
    // fixedUpdate(dt), pushing dynamic bodies out of its way.
    void moveKinematic(VoxelObject& object, glm::vec3 position, glm::quat rotation, float dt);

    // ignore: an object to skip (e.g. the vehicle casting the ray).
    std::optional<SceneHit> raycast(glm::vec3 origin, glm::vec3 dir, float maxDistance, const VoxelObject* ignore = nullptr);

    // Breaks voxels in a sphere in every object (respecting material hardness), splits off
    // loose pieces and pushes nearby dynamic bodies away. Returns the number of voxels removed.
    int explode(glm::vec3 center, float radius, float strength = 1.0f);

    const std::vector<std::unique_ptr<VoxelObject>>& objects() const { return m_objects; }
    PhysicsWorld& physics() { return m_physics; }
    DestructionSettings destruction;
    // Optional: where blasts throw their voxel debris (owned by the game, drawn by the renderer).
    ParticleSystem* particles = nullptr;
    const SceneStats& stats() const { return m_stats; }

private:
    void processChanges();
    struct Piece {
        std::unique_ptr<VoxelObject> object;
        glm::vec3 linearVelocity;
        glm::vec3 angularVelocity;
    };
    void splitIslands(size_t index, std::vector<Piece>& spawned);
    void removeAt(size_t index);
    void emitDebris(const VoxelObject& o, const std::vector<VoxelObject::RemovedVoxel>& gone, glm::vec3 center, float radius);
    int m_dustThisSplit = 0;
    VoxelObject& add(VoxelObject&& object, BodyType type, glm::vec3 lin, glm::vec3 ang, const VoxelShapeRef& shape);

    PhysicsWorld m_physics;
    std::vector<std::unique_ptr<VoxelObject>> m_objects;
    SceneStats m_stats;
};

} // namespace voxel
