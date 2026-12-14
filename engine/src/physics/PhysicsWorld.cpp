#include "voxel/physics/PhysicsWorld.h"
#include "voxel/core/Log.h"
#include "voxel/world/VoxelObject.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <thread>
#include <unordered_map>
#include <vector>

namespace voxel {
namespace {

namespace Layers {
constexpr JPH::ObjectLayer NonMoving = 0;
constexpr JPH::ObjectLayer Moving = 1;
constexpr JPH::uint Count = 2;
} // namespace Layers

namespace BroadLayers {
constexpr JPH::BroadPhaseLayer NonMoving(0);
constexpr JPH::BroadPhaseLayer Moving(1);
constexpr JPH::uint Count = 2;
} // namespace BroadLayers

class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return BroadLayers::Count; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer l) const override {
        return l == Layers::NonMoving ? BroadLayers::NonMoving : BroadLayers::Moving;
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer l) const override {
        return l == BroadLayers::NonMoving ? "NonMoving" : "Moving";
    }
#endif
};

class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer l, JPH::BroadPhaseLayer b) const override {
        return l == Layers::Moving || b == BroadLayers::Moving;
    }
};

class ObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a == Layers::Moving || b == Layers::Moving;
    }
};

JPH::Vec3 toJ(glm::vec3 v) { return {v.x, v.y, v.z}; }
JPH::Quat toJ(glm::quat q) { return {q.x, q.y, q.z, q.w}; }
glm::vec3 toG(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
glm::quat toG(JPH::QuatArg q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }

void joltTrace(const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    log::info("[jolt] ", buf);
}

#ifdef JPH_ENABLE_ASSERTS
bool joltAssert(const char* expr, const char* msg, const char* file, JPH::uint line) {
    log::error("[jolt] assert ", expr, " ", (msg ? msg : ""), " at ", file, ":", line);
    return true; // break into the debugger
}
#endif

int s_joltRefs = 0;

void joltAcquire() {
    if (s_joltRefs++ > 0) return;
    JPH::RegisterDefaultAllocator();
    JPH::Trace = joltTrace;
    JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = joltAssert;)
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
}

void joltRelease() {
    if (--s_joltRefs > 0) return;
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

struct Box {
    glm::ivec3 min, max; // max exclusive
    Material material;
};

// Greedy decomposition of the solid voxels in [lo, hi) into few axis-aligned boxes of a single
// material each (so each box gets the right density): grow along X, then Y, then Z.
std::vector<Box> greedyBoxes(const VoxelObject& obj, glm::ivec3 lo, glm::ivec3 hi) {
    const glm::ivec3 d = hi - lo;
    std::vector<uint8_t> used(size_t(d.x) * d.y * d.z, 0);
    auto idx = [&](int x, int y, int z) { return size_t(x - lo.x) + size_t(d.x) * (size_t(y - lo.y) + size_t(d.y) * size_t(z - lo.z)); };
    Material current = Material::Generic;
    auto free = [&](int x, int y, int z) {
        uint8_t v = obj.get({x, y, z});
        return v != 0 && !used[idx(x, y, z)] && obj.palette().materials[v] == current;  // never a fluid: current isn't
    };

    std::vector<Box> boxes;
    for (int z = lo.z; z < hi.z; ++z)
        for (int y = lo.y; y < hi.y; ++y)
            for (int x = lo.x; x < hi.x; ++x) {
                const uint8_t v0 = obj.get({x, y, z});
                if (v0 == 0 || used[idx(x, y, z)] || isFluid(obj.palette().materials[v0])) continue; // water doesn't collide
                current = obj.palette().materials[v0];
                int x1 = x + 1;
                while (x1 < hi.x && free(x1, y, z)) ++x1;
                int y1 = y + 1;
                for (; y1 < hi.y; ++y1) {
                    bool ok = true;
                    for (int xi = x; xi < x1 && ok; ++xi) ok = free(xi, y1, z);
                    if (!ok) break;
                }
                int z1 = z + 1;
                for (; z1 < hi.z; ++z1) {
                    bool ok = true;
                    for (int yi = y; yi < y1 && ok; ++yi)
                        for (int xi = x; xi < x1 && ok; ++xi) ok = free(xi, yi, z1);
                    if (!ok) break;
                }
                for (int zi = z; zi < z1; ++zi)
                    for (int yi = y; yi < y1; ++yi)
                        for (int xi = x; xi < x1; ++xi) used[idx(xi, yi, zi)] = 1;
                boxes.push_back({{x, y, z}, {x1, y1, z1}, current});
            }
    return boxes;
}

// Sub-shape for one chunk, positioned relative to the chunk's own origin. Null when empty.
JPH::ShapeRefC buildChunkShape(const VoxelObject& obj, int chunk, int& boxCount) {
    const glm::ivec3 lo = obj.chunkMin(chunk), hi = obj.chunkMax(chunk);
    const std::vector<Box> boxes = greedyBoxes(obj, lo, hi);
    boxCount += int(boxes.size());
    if (boxes.empty()) return nullptr;

    const float s = obj.voxelSize();
    JPH::StaticCompoundShapeSettings compound;
    for (const Box& b : boxes) {
        glm::vec3 halfExtent = glm::vec3(b.max - b.min) * (0.5f * s);
        glm::vec3 center = (glm::vec3(b.min + b.max) * 0.5f - glm::vec3(lo)) * s;
        float convexRadius = std::min(0.02f, glm::min(halfExtent.x, glm::min(halfExtent.y, halfExtent.z)) * 0.5f);
        auto* box = new JPH::BoxShapeSettings(toJ(halfExtent), convexRadius);
        box->SetDensity(materialInfo(b.material).density);
        compound.AddShape(toJ(center), JPH::Quat::sIdentity(), box);
    }
    auto result = compound.Create();
    if (result.HasError()) {
        log::error("Voxel chunk shape failed for ", obj.name, ": ", result.GetError().c_str());
        return nullptr;
    }
    return result.Get();
}

// Chunk origin relative to the grid center (= body origin), in meters.
JPH::Vec3 chunkOffset(const VoxelObject& obj, int chunk) {
    return toJ((glm::vec3(obj.chunkMin(chunk)) - glm::vec3(obj.dims()) * 0.5f) * obj.voxelSize());
}

} // namespace

class VoxelShape {
public:
    JPH::Ref<JPH::MutableCompoundShape> shape;
    int chunks = 0, boxes = 0;
    float buildMs = 0.0f;
};

VoxelShapeRef PhysicsWorld::buildVoxelShape(const VoxelObject& obj) {
    auto t0 = std::chrono::steady_clock::now();
    JPH::MutableCompoundShapeSettings settings;
    int boxes = 0, chunks = 0;
    for (int c = 0; c < obj.chunkCount(); ++c)
        if (JPH::ShapeRefC cs = buildChunkShape(obj, c, boxes)) {
            settings.AddShape(chunkOffset(obj, c), JPH::Quat::sIdentity(), cs, uint32_t(c));
            ++chunks;
        }
    if (chunks == 0) return nullptr;
    auto result = settings.Create();
    if (result.HasError()) {
        log::error("Voxel shape failed for ", obj.name, ": ", result.GetError().c_str());
        return nullptr;
    }
    auto out = std::make_shared<VoxelShape>();
    out->shape = static_cast<JPH::MutableCompoundShape*>(const_cast<JPH::Shape*>(result.Get().GetPtr()));
    out->chunks = chunks;
    out->boxes = boxes;
    out->buildMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return out;
}

struct PhysicsWorld::Impl {
    BroadPhaseLayers broadPhaseLayers;
    ObjectVsBroadPhase objectVsBroadPhase;
    ObjectPairs objectPairs;
    std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator;
    std::unique_ptr<JPH::JobSystemThreadPool> jobSystem;
    JPH::PhysicsSystem system;
    JPH::BodyID ground;
    bool groundEnabled = true;
    PhysicsStats stats;

    JPH::BodyInterface& bodies() { return system.GetBodyInterface(); }
    const JPH::BodyInterface& bodies() const { return system.GetBodyInterface(); }

    // Body handle -> its mutable compound (one sub-shape per non-empty chunk, user data = chunk index).
    std::unordered_map<BodyHandle, JPH::Ref<JPH::MutableCompoundShape>> voxelShapes;
};
PhysicsWorld::PhysicsWorld() : m(std::make_unique<Impl>()) {
    joltAcquire();
    m->tempAllocator = std::make_unique<JPH::TempAllocatorImpl>(64 * 1024 * 1024);
    int threads = std::max(1, int(std::thread::hardware_concurrency()) - 1);
    m->jobSystem = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, threads);

    const JPH::uint maxBodies = 65536, maxBodyPairs = 65536, maxContacts = 20480;
    m->system.Init(maxBodies, 0, maxBodyPairs, maxContacts, m->broadPhaseLayers, m->objectVsBroadPhase, m->objectPairs);

    // Infinite-ish ground slab with its top at y = 0.
    JPH::BodyCreationSettings ground(new JPH::BoxShape(JPH::Vec3(2000.0f, 1.0f, 2000.0f)), JPH::RVec3(0, -1, 0),
                                     JPH::Quat::sIdentity(), JPH::EMotionType::Static, Layers::NonMoving);
    ground.mFriction = 0.8f;
    m->ground = m->bodies().CreateAndAddBody(ground, JPH::EActivation::DontActivate);
    log::info("Physics: Jolt ready, ", threads, " worker threads");
}

PhysicsWorld::~PhysicsWorld() {
    // Remove whatever is still in the world before tearing Jolt down. GetBodies lists every body
    // that exists, also the ground slab when setGroundPlane(false) took it out of the world: that one
    // is only destroyed (removing it again, or destroying it twice, crashed on exit).
    JPH::BodyIDVector ids;
    m->system.GetBodies(ids);
    for (auto id : ids) {
        if (m->bodies().IsAdded(id)) m->bodies().RemoveBody(id);
        m->bodies().DestroyBody(id);
    }
    m.reset();
    joltRelease();
}

void PhysicsWorld::setGroundPlane(bool enabled) {
    if (enabled == m->groundEnabled) return;
    if (enabled) m->bodies().AddBody(m->ground, JPH::EActivation::DontActivate);
    else m->bodies().RemoveBody(m->ground);
    m->groundEnabled = enabled;
}

bool PhysicsWorld::groundPlane() const { return m->groundEnabled; }

void PhysicsWorld::step(float dt) {
    auto t0 = std::chrono::steady_clock::now();
    m->system.Update(dt, 1, m->tempAllocator.get(), m->jobSystem.get());
    m->stats.lastStepMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

BodyHandle PhysicsWorld::createVoxelBody(const VoxelObject& obj, BodyType type, glm::vec3 lin, glm::vec3 ang,
                                         const VoxelShapeRef& prebuilt) {
    VoxelShapeRef built = prebuilt ? prebuilt : buildVoxelShape(obj);
    if (!built) return kInvalidBody;
    JPH::Ref<JPH::MutableCompoundShape> shape = built->shape;
    m->stats.lastShapeChunks = built->chunks;
    m->stats.lastShapeBoxes = built->boxes;
    m->stats.lastShapeBuildMs = prebuilt ? 0.0f : built->buildMs; // a prebuilt shape cost this thread nothing

    const bool dynamic = type == BodyType::Dynamic, kinematic = type == BodyType::Kinematic;
    JPH::BodyCreationSettings s(shape, JPH::RVec3(toJ(obj.position)), toJ(glm::normalize(obj.rotation)),
                                dynamic ? JPH::EMotionType::Dynamic : kinematic ? JPH::EMotionType::Kinematic : JPH::EMotionType::Static,
                                dynamic || kinematic ? Layers::Moving : Layers::NonMoving);
    s.mFriction = 0.7f;
    s.mRestitution = 0.05f;
    if (dynamic) {
        s.mMotionQuality = JPH::EMotionQuality::LinearCast; // small fast debris shouldn't tunnel
        s.mLinearVelocity = toJ(lin);
        s.mAngularVelocity = toJ(ang);
    }
    if (kinematic) s.mAllowSleeping = false;
    JPH::BodyID id = m->bodies().CreateAndAddBody(s, dynamic || kinematic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    if (id.IsInvalid()) {
        log::error("Physics: out of bodies");
        return kInvalidBody;
    }
    m->voxelShapes[id.GetIndexAndSequenceNumber()] = shape;
    return id.GetIndexAndSequenceNumber();
}

void PhysicsWorld::updateVoxelShape(BodyHandle h, const VoxelObject& obj, const std::vector<int>& chunks) {
    auto it = m->voxelShapes.find(h);
    if (it == m->voxelShapes.end() || chunks.empty()) return;
    auto t0 = std::chrono::steady_clock::now();
    JPH::MutableCompoundShape& shape = *it->second;
    const JPH::Vec3 prevCom = shape.GetCenterOfMass();

    auto findSubShape = [&](uint32_t chunk) -> int {
        for (JPH::uint i = 0; i < shape.GetNumSubShapes(); ++i)
            if (shape.GetSubShape(i).mUserData == chunk) return int(i);
        return -1;
    };

    int boxes = 0, rebuilt = 0;
    std::vector<int> unique = chunks;
    std::sort(unique.begin(), unique.end());
    unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
    for (int c : unique) {
        JPH::ShapeRefC cs = buildChunkShape(obj, c, boxes);
        int sub = findSubShape(uint32_t(c));
        if (!cs) {
            // A compound can't be empty; the Scene removes objects that have no voxels left.
            if (sub >= 0 && shape.GetNumSubShapes() > 1) shape.RemoveShape(JPH::uint(sub));
        } else if (sub >= 0) {
            shape.ModifyShape(JPH::uint(sub), chunkOffset(obj, c), JPH::Quat::sIdentity(), cs);
        } else {
            shape.AddShape(chunkOffset(obj, c), JPH::Quat::sIdentity(), cs, uint32_t(c));
        }
        ++rebuilt;
    }
    shape.AdjustCenterOfMass();
    m->bodies().NotifyShapeChanged(JPH::BodyID(h), prevCom, true, JPH::EActivation::Activate);

    m->stats.lastShapeChunks = rebuilt;
    m->stats.lastShapeBoxes = boxes;
    m->stats.lastShapeBuildMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::shared_ptr<void> PhysicsWorld::removeBody(BodyHandle h) {
    if (h == kInvalidBody) return {};
    JPH::BodyID id(h);
    std::shared_ptr<void> shape;
    if (auto it = m->voxelShapes.find(h); it != m->voxelShapes.end()) {
        shape = std::make_shared<JPH::Ref<JPH::MutableCompoundShape>>(std::move(it->second));
        m->voxelShapes.erase(it);
    }
    m->bodies().RemoveBody(id);
    m->bodies().DestroyBody(id);
    return shape;
}

void PhysicsWorld::getTransform(BodyHandle h, glm::vec3& p, glm::quat& r) const {
    JPH::RVec3 pos;
    JPH::Quat rot;
    m->bodies().GetPositionAndRotation(JPH::BodyID(h), pos, rot);
    p = toG(JPH::Vec3(pos));
    r = toG(rot);
}

void PhysicsWorld::setTransform(BodyHandle h, glm::vec3 p, glm::quat r) {
    m->bodies().SetPositionAndRotation(JPH::BodyID(h), JPH::RVec3(toJ(p)), toJ(glm::normalize(r)), JPH::EActivation::Activate);
}

void PhysicsWorld::moveKinematic(BodyHandle h, glm::vec3 p, glm::quat r, float dt) {
    m->bodies().MoveKinematic(JPH::BodyID(h), JPH::RVec3(toJ(p)), toJ(glm::normalize(r)), std::max(dt, 1e-4f));
}

glm::vec3 PhysicsWorld::linearVelocity(BodyHandle h) const { return toG(m->bodies().GetLinearVelocity(JPH::BodyID(h))); }
glm::vec3 PhysicsWorld::angularVelocity(BodyHandle h) const { return toG(m->bodies().GetAngularVelocity(JPH::BodyID(h))); }
glm::vec3 PhysicsWorld::pointVelocity(BodyHandle h, glm::vec3 p) const {
    return toG(m->bodies().GetPointVelocity(JPH::BodyID(h), JPH::RVec3(toJ(p))));
}
glm::vec3 PhysicsWorld::centerOfMass(BodyHandle h) const {
    return toG(JPH::Vec3(m->bodies().GetCenterOfMassPosition(JPH::BodyID(h))));
}

float PhysicsWorld::mass(BodyHandle h) const {
    JPH::BodyLockRead lock(m->system.GetBodyLockInterface(), JPH::BodyID(h));
    if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return 0.0f;
    return 1.0f / lock.GetBody().GetMotionProperties()->GetInverseMass();
}

bool PhysicsWorld::isDynamic(BodyHandle h) const {
    return m->bodies().GetMotionType(JPH::BodyID(h)) == JPH::EMotionType::Dynamic;
}

void PhysicsWorld::addImpulse(BodyHandle h, glm::vec3 impulse) { m->bodies().AddImpulse(JPH::BodyID(h), toJ(impulse)); }
void PhysicsWorld::addImpulse(BodyHandle h, glm::vec3 impulse, glm::vec3 p) {
    m->bodies().AddImpulse(JPH::BodyID(h), toJ(impulse), JPH::RVec3(toJ(p)));
}
void PhysicsWorld::wake(BodyHandle h) { m->bodies().ActivateBody(JPH::BodyID(h)); }
void PhysicsWorld::addForce(BodyHandle h, glm::vec3 f) { m->bodies().AddForce(JPH::BodyID(h), toJ(f)); }
void PhysicsWorld::addForce(BodyHandle h, glm::vec3 f, glm::vec3 p) {
    m->bodies().AddForce(JPH::BodyID(h), toJ(f), JPH::RVec3(toJ(p)));
}
void PhysicsWorld::addTorque(BodyHandle h, glm::vec3 t) { m->bodies().AddTorque(JPH::BodyID(h), toJ(t)); }

void PhysicsWorld::setMass(BodyHandle h, float mass) {
    JPH::BodyLockWrite lock(m->system.GetBodyLockInterface(), JPH::BodyID(h));
    if (!lock.Succeeded() || !lock.GetBody().IsDynamic() || mass <= 0.0f) return;
    lock.GetBody().GetMotionProperties()->ScaleToMass(mass);
}

void PhysicsWorld::setDamping(BodyHandle h, float linear, float angular) {
    JPH::BodyLockWrite lock(m->system.GetBodyLockInterface(), JPH::BodyID(h));
    if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return;
    lock.GetBody().GetMotionProperties()->SetLinearDamping(linear);
    lock.GetBody().GetMotionProperties()->SetAngularDamping(angular);
}

void PhysicsWorld::setAllowSleeping(BodyHandle h, bool allow) {
    JPH::BodyLockWrite lock(m->system.GetBodyLockInterface(), JPH::BodyID(h));
    if (lock.Succeeded() && lock.GetBody().IsDynamic()) lock.GetBody().SetAllowSleeping(allow);
}

void PhysicsWorld::setFriction(BodyHandle h, float friction) { m->bodies().SetFriction(JPH::BodyID(h), friction); }
void PhysicsWorld::setContinuousCollision(BodyHandle h, bool enabled) {
    m->bodies().SetMotionQuality(JPH::BodyID(h), enabled ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete);
}

void PhysicsWorld::setGravity(glm::vec3 g) { m->system.SetGravity(toJ(g)); }
glm::vec3 PhysicsWorld::gravity() const { return toG(m->system.GetGravity()); }

PhysicsStats PhysicsWorld::stats() const {
    PhysicsStats s = m->stats;
    s.bodies = int(m->system.GetNumBodies());
    s.activeBodies = int(m->system.GetNumActiveBodies(JPH::EBodyType::RigidBody));
    return s;
}

} // namespace voxel
