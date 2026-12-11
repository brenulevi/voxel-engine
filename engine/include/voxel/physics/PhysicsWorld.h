#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace voxel {

class VoxelObject;

// Kinematic: moved by the game (moveKinematic), pushes dynamic bodies but isn't pushed back. For
// things simulated elsewhere, like another player's vehicle in multiplayer.
enum class BodyType { Static, Dynamic, Kinematic };

using BodyHandle = uint32_t;

// A voxel collision shape built ahead of time, on any thread (PhysicsWorld::buildVoxelShape), so only
// adding the body is left for the thread that owns the physics world. Use it for one body only.
class VoxelShape;
using VoxelShapeRef = std::shared_ptr<VoxelShape>;
constexpr BodyHandle kInvalidBody = 0xFFFFFFFFu;

struct PhysicsStats {
    int bodies = 0;
    int activeBodies = 0;
    int lastShapeChunks = 0;     // chunks rebuilt by the most recent shape build/update
    int lastShapeBoxes = 0;      // boxes in those chunks
    float lastShapeBuildMs = 0.0f;
    float lastStepMs = 0.0f;
};

// Thin wrapper over Jolt Physics. Keeps Jolt types out of the rest of the engine.
// Voxel bodies use the grid center as their origin, so body position == VoxelObject::position.
class PhysicsWorld {
public:
    PhysicsWorld();
    ~PhysicsWorld();
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    void step(float dt);

    // Builds the collision shape from the object's voxels: one sub-shape per non-empty chunk,
    // each a compound of boxes found by greedily merging voxels.
    // Returns kInvalidBody if the object has no solid voxels. With shape (from buildVoxelShape for
    // this object, unchanged since), the shape isn't built again.
    BodyHandle createVoxelBody(const VoxelObject& object, BodyType type,
                               glm::vec3 linearVelocity = glm::vec3(0.0f),
                               glm::vec3 angularVelocity = glm::vec3(0.0f), const VoxelShapeRef& shape = nullptr);
    // The shape createVoxelBody would build, built on the calling thread (any thread; Jolt shape
    // creation is thread-safe). Null when the object has no solid voxels.
    static VoxelShapeRef buildVoxelShape(const VoxelObject& object);
    // Rebuilds only the given chunks' sub-shapes after their voxels changed. Keeps the body where it is.
    void updateVoxelShape(BodyHandle body, const VoxelObject& object, const std::vector<int>& chunks);
    // Returns the body's voxel shape, if it had one, so its last reference (freeing hundreds of
    // sub-shapes) can be dropped on another thread; ignore it to free the shape here.
    std::shared_ptr<void> removeBody(BodyHandle body);

    void getTransform(BodyHandle body, glm::vec3& position, glm::quat& rotation) const;
    void setTransform(BodyHandle body, glm::vec3 position, glm::quat rotation);
    // Kinematic bodies: reach this transform at the end of the next step of dt (velocities follow).
    void moveKinematic(BodyHandle body, glm::vec3 position, glm::quat rotation, float dt);
    glm::vec3 linearVelocity(BodyHandle body) const;
    glm::vec3 angularVelocity(BodyHandle body) const;
    glm::vec3 pointVelocity(BodyHandle body, glm::vec3 worldPoint) const;
    glm::vec3 centerOfMass(BodyHandle body) const;
    float mass(BodyHandle body) const; // 0 for static bodies
    bool isDynamic(BodyHandle body) const;

    void addImpulse(BodyHandle body, glm::vec3 impulse);
    void addImpulse(BodyHandle body, glm::vec3 impulse, glm::vec3 worldPoint);
    void wake(BodyHandle body);
    // Forces act for the next step only: call before every step(). They wake the body.
    void addForce(BodyHandle body, glm::vec3 force);
    void addForce(BodyHandle body, glm::vec3 force, glm::vec3 worldPoint);
    void addTorque(BodyHandle body, glm::vec3 torque);
    // Scales mass and inertia together (keeps the shape's mass distribution), e.g. for a vehicle
    // whose voxels are only its outside. Shape changes recompute mass from the voxels again.
    void setMass(BodyHandle body, float mass);
    void setDamping(BodyHandle body, float linear, float angular); // Jolt defaults: 0.05, 0.05
    void setAllowSleeping(BodyHandle body, bool allow);
    void setFriction(BodyHandle body, float friction);
    // Continuous collision (on by default so small fast debris doesn't tunnel). Big bodies made of
    // many boxes, like vehicles, are much cheaper to step without it.
    void setContinuousCollision(BodyHandle body, bool enabled);

    void setGravity(glm::vec3 g);
    // The built-in flat ground slab (top at y = 0). Turn it off when terrain provides the ground.
    void setGroundPlane(bool enabled);
    bool groundPlane() const;
    glm::vec3 gravity() const;

    PhysicsStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace voxel
