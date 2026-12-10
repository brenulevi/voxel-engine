#pragma once
#include "voxel/world/VoxelObject.h"
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace voxel {

class Scene;

// --- Description of an airplane ---------------------------------------------------------
// Body space is the voxel object's: origin at the grid center, -Z forward (the nose), +Y up,
// +X right. Lengths in meters, angles in radians.

// A lifting surface (a wing panel, the stabilizer, the fin) treated as one blade element:
// lift and drag from its angle of attack, a linear lift curve that stalls into flat-plate
// behavior, and induced drag from the aspect ratio. Moments come from where the forces act,
// so stability (tail behind the center of mass, dihedral, fin) emerges from the layout.
struct AeroSurface {
    enum class Control { None, Pitch, Roll, Yaw, Flap };
    std::string name;
    glm::vec3 position{0.0f};      // aerodynamic center (quarter chord)
    glm::vec3 normal{0, 1, 0};     // lift axis at zero angle of attack (wings: up, fin: -X)
    glm::vec3 span{1, 0, 0};       // along the span; chord forward = cross(normal, span) must be -Z
    float area = 1.0f;             // m^2
    float aspectRatio = 6.0f;      // of the whole wing this panel belongs to
    float incidence = 0.0f;        // set angle relative to the body, plus camber (zero-lift angle)
    float stallAngle = 0.26f;      // angle of attack where the linear lift curve ends (~15 deg)
    float zeroLiftDrag = 0.01f;    // CD0
    Control control = Control::None;
    float controlSign = 1.0f;      // e.g. -1 for the right aileron
    float maxDeflection = 0.35f;   // control surface travel
    float effectiveness = 0.45f;   // angle-of-attack change per radian of deflection (flap chord ratio)
    bool inDownwash = false;       // behind the wing: sees part of the wing's angle of attack taken away
    bool inPropWash = false;       // gets the propeller's slipstream (works at low airspeed, on the ground)
    // Voxels of this surface in the model's grid (max exclusive). When voxels there are destroyed
    // the surface loses area in proportion, so a shot-off wing really stops lifting.
    glm::ivec3 voxelMin{0}, voxelMax{0};
};

// A wheel on a raycast suspension. The ray starts at `attach` and goes down the body's -Y.
struct AirplaneWheel {
    glm::vec3 attach{0.0f};
    float length = 0.7f;          // attach point to the bottom of the tire, suspension fully extended
    float stiffness = 30000.0f;   // N/m
    float damping = 3000.0f;      // N*s/m
    bool steers = false;          // nose wheel, turned by the rudder pedals
    bool brakes = false;
};

struct AirplaneSpec {
    std::string name = "airplane";
    float mass = 1000.0f;            // kg (the voxels only give the mass distribution)
    float enginePower = 120000.0f;   // W at full throttle
    float propEfficiency = 0.8f;
    float staticThrust = 2800.0f;    // N, caps thrust at low speed
    glm::vec3 thrustPoint{0.0f};     // propeller hub
    glm::ivec3 engineMin{0}, engineMax{0}; // engine voxels: thrust scales with how many are left
    float propWashSpeed = 22.0f;     // m/s of slipstream at full throttle, standing still
    float maxNoseSteer = 0.45f;      // rad
    float flapShift = 0.12f;         // rad of extra angle of attack at full flaps
    float flapDrag = 0.04f;          // extra CD0 on flap panels at full flaps
    float downwash = 0.4f;           // d(epsilon)/d(alpha) at the tail
    // Fuselage drag areas (CD * area, m^2) for air along each body axis, applied at dragPoint.
    glm::vec3 bodyDragArea{2.5f, 2.0f, 0.3f}; // x: side, y: top, z: front
    glm::vec3 dragPoint{0.0f};
    std::vector<AeroSurface> surfaces;
    std::vector<AirplaneWheel> wheels;
    float cruiseSpeed = 50.0f;       // m/s, for spawning in the air
};

// Pilot inputs, -1..1 (throttle and flaps 0..1).
struct AirplaneControls {
    float pitch = 0.0f;    // +1 = pull (nose up)
    float roll = 0.0f;     // +1 = roll right
    float yaw = 0.0f;      // +1 = right rudder (nose right)
    float throttle = 0.0f;
    float flaps = 0.0f;
    bool brakes = false;
};

struct AirplaneTelemetry {
    float airspeed = 0.0f;         // m/s true airspeed
    float groundSpeed = 0.0f;
    float altitude = 0.0f;         // m above y = 0
    float heightAboveGround = 0.0f;
    float verticalSpeed = 0.0f;    // m/s
    glm::vec3 velocity{0.0f};      // m/s, world space (the flight path)
    float angleOfAttack = 0.0f;    // rad, of the body
    float sideslip = 0.0f;         // rad
    float gLoad = 1.0f;            // along the body's up axis
    float thrust = 0.0f;           // N
    float lift = 0.0f;             // N, sum of surface lift along world up
    float heading = 0.0f;          // rad, 0 = -Z (north), clockwise
    float pitch = 0.0f, bank = 0.0f;
    float airDensity = 1.225f;
    int wheelsOnGround = 0;
    bool stalled = false;          // a wing panel is past its stall angle
    float lastImpact = 0.0f;       // m/s of speed lost in the last hard hit
    glm::vec3 angularVelocity{0.0f}; // rad/s in body space (x: pitch up, y: yaw left, z: roll left)
    float engineHealth = 1.0f;     // fraction of engine voxels left
    float wingHealth = 1.0f;       // fraction of wing panel voxels left (all panels)
};

// A voxel model and the flight description that matches it.
struct AirplaneModel {
    VoxelObject object;
    AirplaneSpec spec;
};

// A small single-engine low-wing sport trainer (about 8 m long, 10 m span, 1000 kg, 300 hp).
// The wing is placed for a stable static margin from the voxels' actual center of mass, and the
// stabilizer's incidence trims it for level flight near cruise speed.
AirplaneModel buildTrainerAirplane();

// Applies an airplane's forces to its voxel object's body each fixed step. The object is owned by
// the Scene; keep the Airplane alongside it and call fixedUpdate before Scene::fixedUpdate.
class Airplane {
public:
    // Ground height under a point (e.g. the terrain map), used besides voxel raycasts so wheels
    // and the hull never sink through ground whose voxel tiles haven't streamed in yet.
    using GroundHeightFn = std::function<float(float x, float z)>;

    explicit Airplane(AirplaneSpec spec);

    // Sets the body's mass, damping and sleeping for flight. Call once after Scene::add.
    void attach(Scene& scene, VoxelObject& object);
    void fixedUpdate(Scene& scene, VoxelObject& object, float dt, const GroundHeightFn& groundHeight = {});

    AirplaneControls controls;       // what the pilot asks for

    // Mouse aim (War Thunder style): a world direction the pilot wants to fly towards. When set, an
    // "instructor" works stick and rudder every step to turn the nose there: it banks into the turn
    // and pulls, levels the wings once the nose is on target, and eases off near the stall. Axes of
    // `controls` that are held (not zero, e.g. keys) override the instructor on that axis.
    std::optional<glm::vec3> aim;
    struct Instructor {
        float pitchGain = 3.0f, pitchDamping = 0.9f;
        float rollGain = 1.8f, rollDamping = 0.7f;
        float maxBank = 1.2f;       // rad (70 deg)
        float yawGain = 2.0f, yawDamping = 0.6f;
        float maxAlpha = 0.19f;     // rad: pulls no harder than this angle of attack (stall is ~0.26)
        float trimRate = 0.5f;      // how fast it learns the stick it needs to hold the nose on the aim (1/s)
        float bankPerHeading = 2.5f; // bank (rad) per rad of heading error, up to maxBank
    } instructor;
    const AirplaneControls& lastInputs() const { return m_inputs; } // stick and rudder used, after the instructor
    const AirplaneControls& surfaces() const { return m_actual; } // after control surface travel time
    const AirplaneTelemetry& telemetry() const { return m_telemetry; }
    const AirplaneSpec& spec() const { return m_spec; }

    bool crashDamage = true;         // hard impacts blast voxels off the airplane and what it hit
    float crashSpeed = 14.0f;        // m/s of speed lost in one step that counts as a crash

private:
    float surfaceForce(const AeroSurface& s, float deflection, float flapShift, float bodyAlpha, glm::vec3 airLocal,
                       float rho, glm::vec3& forceLocal) const;
    void wheels(Scene& scene, VoxelObject& object, float dt, const GroundHeightFn& groundHeight);

    AirplaneSpec m_spec;
    AirplaneControls m_actual;
    AirplaneTelemetry m_telemetry;
    glm::vec3 m_prevVelocity{0.0f};
    bool m_hasPrev = false;
    float m_crashCooldown = 0.0f;
    void updateDamage(Scene& scene, VoxelObject& object);
    AirplaneControls steer(glm::quat rotation, glm::vec3 angularVelocityLocal, float bodyAlpha, float dt);
    float m_pitchTrim = 0.0f, m_yawTrim = 0.0f; // instructor's integral terms: hold the nose exactly on the aim
    AirplaneControls m_inputs;
    uint32_t m_massVersion = 0;      // object content version the mass and health were set for
    size_t m_fullSolidCount = 0;
    std::vector<int> m_surfaceFull;  // voxels each surface had when attached
    std::vector<float> m_surfaceHealth;
    int m_engineFull = 0;
    float m_engineHealth = 1.0f;
};

} // namespace voxel
