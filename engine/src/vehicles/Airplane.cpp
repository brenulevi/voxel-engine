#include "voxel/vehicles/Airplane.h"
#include "voxel/core/Log.h"
#include "voxel/physics/PhysicsWorld.h"
#include "voxel/world/Scene.h"
#include <algorithm>
#include <cmath>

namespace voxel {

namespace {

constexpr float kGravity = 9.81f;
constexpr float kPi = 3.14159265f;

float airDensity(float altitude) { return 1.225f * std::exp(-std::max(altitude, 0.0f) / 8500.0f); }

float smooth01(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float moveTowards(float current, float target, float maxDelta) {
    return current + std::clamp(target - current, -maxDelta, maxDelta);
}

int countSolid(const VoxelObject& o, glm::ivec3 lo, glm::ivec3 hi) {
    lo = glm::max(lo, glm::ivec3(0));
    hi = glm::min(hi, o.dims());
    int n = 0;
    for (int z = lo.z; z < hi.z; ++z)
        for (int y = lo.y; y < hi.y; ++y)
            for (int x = lo.x; x < hi.x; ++x) n += o.get({x, y, z}) != 0;
    return n;
}

// Lift slope of a finite wing (per radian).
float liftSlope(float aspectRatio) { return 2.0f * kPi * aspectRatio / (aspectRatio + 2.0f); }

// --- The trainer's voxel model -------------------------------------------------------------

enum : uint8_t { Skin = 1, Stripe, Cowl, Glass, Prop, Spinner, Tire, Strut, Control, Tip, EngineBlock };

Palette trainerPalette() {
    Palette p;
    p.set(Skin,        {232, 234, 236, 255}, Material::Generic);
    p.set(Stripe,      {196, 48, 40, 255},   Material::Generic);
    p.set(Cowl,        {60, 66, 78, 255},    Material::Generic);
    p.set(Glass,       {120, 160, 190, 255}, Material::Glass);
    p.set(Prop,        {35, 35, 38, 255},    Material::Metal);
    p.set(Spinner,     {196, 48, 40, 255},   Material::Metal);
    p.set(Tire,        {28, 28, 30, 255},    Material::Generic);
    p.set(Strut,       {150, 155, 160, 255}, Material::Metal);
    p.set(Control,     {200, 204, 210, 255}, Material::Generic);
    p.set(Tip,         {196, 48, 40, 255},   Material::Generic);
    p.set(EngineBlock, {80, 80, 84, 255},    Material::Metal);
    return p;
}

struct TrainerLayout {
    // Grid: X = span (center 52), Y = up (wheel bottoms at 0), Z = length (nose at 0, -Z is forward).
    static constexpr glm::ivec3 dims{104, 30, 86};
    static constexpr int cx = 52;
    static constexpr int chord = 16;      // wing chord, voxels
    static constexpr int halfSpan = 50;
    static constexpr int wingY = 7;       // wing bottom at the root
    static constexpr int noseGearZ = 12;
    static constexpr float dihedral = 0.07f; // rise per voxel of span (4 deg)

    // Fuselage cross-section along z: half width, half height, center height (voxels).
    static void section(float z, float& hw, float& hh, float& yc) {
        if (z < 18.0f) {                       // engine cowling
            const float t = std::clamp((z - 3.0f) / 15.0f, 0.0f, 1.0f);
            hw = 3.5f + 2.0f * std::sqrt(t);
            hh = 4.0f + 1.8f * std::sqrt(t);
            yc = 13.0f;
        } else if (z < 42.0f) {                // cabin
            hw = 5.5f;
            hh = 5.8f + 1.2f * smooth01(18.0f, 26.0f, z) * (1.0f - smooth01(34.0f, 44.0f, z));
            yc = 13.0f + 0.6f * smooth01(18.0f, 26.0f, z);
        } else {                               // tail cone
            const float t = std::clamp((z - 42.0f) / 40.0f, 0.0f, 1.0f);
            hw = 5.5f - 4.0f * t;
            hh = 5.8f - 3.6f * t;
            yc = 13.6f + 3.0f * t;
        }
    }
};

// Fills the whole model with the wing's leading edge at wingZ and the main gear at gearZ.
void paintTrainer(VoxelObject& o, int wingZ, int gearZ) {
    using L = TrainerLayout;
    const glm::ivec3 d = L::dims;
    std::vector<uint8_t> v(size_t(d.x) * d.y * d.z, 0);
    auto at = [&](int x, int y, int z) -> uint8_t& { return v[size_t(x) + size_t(d.x) * (size_t(y) + size_t(d.y) * size_t(z))]; };
    auto put = [&](int x, int y, int z, uint8_t c) {
        if (x >= 0 && y >= 0 && z >= 0 && x < d.x && y < d.y && z < d.z) at(x, y, z) = c;
    };

    // Fuselage.
    for (int z = 3; z < 82; ++z) {
        float hw, hh, yc;
        L::section(float(z) + 0.5f, hw, hh, yc);
        for (int y = 0; y < d.y; ++y)
            for (int x = 0; x < d.x; ++x) {
                const float dx = (float(x) + 0.5f - float(L::cx)) / hw, dy = (float(y) + 0.5f - yc) / hh;
                if (dx * dx + dy * dy > 1.0f) continue;
                uint8_t c = Skin;
                const float rel = float(y) + 0.5f - yc;
                if (z < 18) c = Cowl;
                else if (rel > -1.6f && rel < -0.4f) c = Stripe;          // cheat line along the side
                if (z >= 20 && z < 38 && rel > 1.5f) c = Glass;           // canopy
                if (z >= 22 && z < 36 && rel > -0.2f && rel < 2.5f && std::abs(dx) > 0.8f) c = Glass; // side windows
                put(x, y, z, c);
            }
    }
    // Engine block inside the cowling (heavy: puts the center of mass forward).
    for (int z = 5; z < 16; ++z)
        for (int y = 10; y < 17; ++y)
            for (int x = L::cx - 3; x < L::cx + 3; ++x) put(x, y, z, EngineBlock);
    // Spinner and a two-blade propeller.
    for (int z = 0; z < 4; ++z) {
        const float r = 1.0f + float(z) * 0.9f;
        for (int y = 9; y < 18; ++y)
            for (int x = L::cx - 5; x < L::cx + 5; ++x) {
                const float dx = float(x) + 0.5f - float(L::cx), dy = float(y) + 0.5f - 13.0f;
                if (dx * dx + dy * dy <= r * r) put(x, y, z, Spinner);
            }
    }
    for (int y = 4; y < 23; ++y)
        for (int x = L::cx - 1; x < L::cx + 1; ++x) put(x, y, 2, Prop);

    // Wing: two voxels thick, dihedral, red tips, ailerons outboard, flaps inboard.
    for (int x = L::cx - L::halfSpan; x < L::cx + L::halfSpan; ++x) {
        const int ax = std::abs(x - L::cx) + (x < L::cx ? 0 : 1);
        const int y0 = L::wingY + int(float(ax) * L::dihedral);
        // Slight taper outboard of 60% span.
        const int cut = ax > 30 ? (ax - 30) / 7 : 0;
        for (int z = wingZ + cut; z < wingZ + L::chord - cut / 2; ++z) {
            const bool trailing = z >= wingZ + L::chord - 5 - cut / 2;
            uint8_t c = Skin;
            if (trailing && ax > 6) c = Control;
            if (ax > L::halfSpan - 3) c = Tip;
            for (int y = y0; y < y0 + 2; ++y) put(x, y, z, c);
        }
    }
    // Horizontal stabilizer (elevator on its trailing third) and the fin with its rudder.
    for (int x = L::cx - 17; x < L::cx + 17; ++x)
        for (int z = 71; z < 82; ++z) {
            const int ax = std::abs(x - L::cx);
            if (z < 71 + ax / 6) continue; // swept leading edge
            put(x, 17, z, z >= 78 ? Control : Skin);
        }
    for (int y = 17; y < 29; ++y)
        for (int z = 64 + (y - 17); z < 84; ++z)
            for (int x = L::cx - 1; x < L::cx + 1; ++x) put(x, y, z, y > 26 ? Tip : z >= 79 ? Control : Skin);

    // Landing gear: struts and 0.6 m wheels (tricycle).
    auto wheel = [&](int wx, int wz) {
        for (int y = 0; y < 6; ++y)
            for (int z = wz - 3; z < wz + 3; ++z) {
                const float dy = float(y) + 0.5f - 3.0f, dz = float(z) + 0.5f - float(wz);
                if (dy * dy + dz * dz <= 9.0f)
                    for (int x = wx - 1; x < wx + 1; ++x) put(x, y, z, Tire);
            }
    };
    auto strut = [&](int x0, int x1, int z, int yTop) {
        for (int y = 3; y < yTop; ++y) {
            const float t = float(y - 3) / float(std::max(yTop - 3, 1));
            const int x = int(std::round(float(x0) + (float(x1) - float(x0)) * t));
            put(x, y, z, Strut);
            put(x + (x0 < x1 ? 1 : -1), y, z, Strut);
        }
    };
    for (int side : {-1, 1}) {
        const int wx = L::cx + side * 18;
        wheel(wx, gearZ);
        strut(wx - side, L::cx + side * 5, gearZ, 10);
    }
    wheel(L::cx, L::noseGearZ);
    for (int y = 3; y < 10; ++y) put(L::cx, y, L::noseGearZ, Strut);

    o.setData(std::move(v));
}

// Center of mass of the voxels, in grid units.
glm::vec3 voxelCenterOfMass(const VoxelObject& o) {
    glm::dvec3 sum(0.0);
    double total = 0.0;
    const glm::ivec3 d = o.dims();
    for (int z = 0; z < d.z; ++z)
        for (int y = 0; y < d.y; ++y)
            for (int x = 0; x < d.x; ++x) {
                const uint8_t v = o.get({x, y, z});
                if (!v) continue;
                const double m = materialInfo(o.palette().materials[v]).density;
                sum += glm::dvec3(x + 0.5, y + 0.5, z + 0.5) * m;
                total += m;
            }
    return total > 0.0 ? glm::vec3(sum / total) : glm::vec3(d) * 0.5f;
}

} // namespace

AirplaneModel buildTrainerAirplane() {
    using L = TrainerLayout;
    const float vs = 0.1f;
    VoxelObject o(L::dims, vs);
    o.name = "trainer airplane";
    o.setPalette(trainerPalette());

    AirplaneSpec spec;
    spec.name = "trainer";
    spec.mass = 1000.0f;
    // A 300 hp aerobatic-class engine: climbs to cloud base (~900 m) in a minute and a half.
    spec.enginePower = 220000.0f;
    spec.staticThrust = 4800.0f;
    spec.propWashSpeed = 28.0f;

    const float wingArea = 16.0f, wingAR = 6.25f, tailArea = 3.2f, tailAR = 3.6f, finArea = 1.5f, finAR = 1.7f;
    const float staticMargin = 0.12f; // of the chord
    const float downwash = spec.downwash;

    // Place the wing (and main gear) from the center of mass, which itself moves with the wing.
    int wingZ = 26, gearZ = 34;
    glm::vec3 com(0.0f);
    for (int iter = 0; iter < 6; ++iter) {
        paintTrainer(o, wingZ, gearZ);
        com = voxelCenterOfMass(o);
        // Neutral point = lift-slope-weighted mean of the wing's and the tail's aerodynamic centers
        // (the tail's weight reduced by downwash). Put it staticMargin * chord behind the CoM.
        const float aw = liftSlope(wingAR) * wingArea, at = liftSlope(tailAR) * tailArea * (1.0f - downwash);
        const float xTail = (76.5f - com.z) * vs;
        const float xWing = (staticMargin * L::chord * vs * (aw + at) - xTail * at) / aw;
        const int newWingZ = int(std::round(com.z + xWing / vs - 0.25f * L::chord));
        const int newGearZ = int(std::round(com.z + 4.0f));
        if (newWingZ == wingZ && newGearZ == gearZ) break;
        wingZ = std::clamp(newWingZ, 18, 44);
        gearZ = std::clamp(newGearZ, 24, 50);
    }
    paintTrainer(o, wingZ, gearZ);
    com = voxelCenterOfMass(o);

    const glm::vec3 half = glm::vec3(L::dims) * 0.5f;
    auto local = [&](float x, float y, float z) { return (glm::vec3(x, y, z) - half) * vs; };

    // Trim: the stabilizer incidence that balances pitch at cruise speed with the elevator centered.
    const float cruise = 50.0f, q = 0.5f * 1.225f * cruise * cruise, weight = spec.mass * kGravity;
    const float wingAc = float(wingZ) + 0.25f * L::chord;
    const float xW = (wingAc - com.z) * vs, xT = (76.5f - com.z) * vs;
    const float tailLift = -weight * xW / (xT - xW), wingLift = weight - tailLift;
    const float wingCamber = 0.044f, wingIncidence = 0.026f; // zero-lift angle 2.5 deg, set at 1.5 deg
    const float wingAlphaEff = wingLift / (q * wingArea * liftSlope(wingAR));
    const float bodyAlpha = wingAlphaEff - wingCamber - wingIncidence;
    const float tailAlphaEff = tailLift / (q * tailArea * liftSlope(tailAR));
    const float tailIncidence = tailAlphaEff - bodyAlpha * (1.0f - downwash);
    log::info("Trainer: CoM z=", com.z, " y=", com.y, " wing LE z=", wingZ, " gear z=", gearZ, " | trim at ", cruise,
              " m/s: body AoA ", bodyAlpha * 57.3f, " deg, tail incidence ", tailIncidence * 57.3f, " deg, tail lift ",
              tailLift, " N");

    // Wing panels: inboard (with flaps) and outboard (ailerons), each side, with dihedral.
    const float wy = float(L::wingY) + 1.0f;
    for (int side : {-1, 1}) {
        const float dihedral = std::atan(L::dihedral);
        // Span axis points right on both sides (so chord = cross(normal, span) is forward), rising outboard.
        const glm::vec3 spanDir = glm::normalize(glm::vec3(1.0f, float(side) * L::dihedral, 0.0f));
        const glm::vec3 normal = glm::normalize(glm::vec3(-float(side) * std::sin(dihedral), std::cos(dihedral), 0.0f));
        struct Panel { const char* name; float from, to; AeroSurface::Control control; };
        const Panel panels[2] = {{"inner wing", 0.0f, 25.0f, AeroSurface::Control::Flap},
                                 {"outer wing", 25.0f, 50.0f, AeroSurface::Control::Roll}};
        for (const Panel& p : panels) {
            AeroSurface s;
            s.name = std::string(side < 0 ? "left " : "right ") + p.name;
            const float mid = 0.5f * (p.from + p.to);
            s.position = local(float(L::cx) + float(side) * mid, wy + mid * L::dihedral, wingAc);
            s.normal = normal;
            s.span = spanDir;
            s.area = wingArea * 0.25f;
            s.aspectRatio = wingAR;
            s.incidence = wingIncidence + wingCamber;
            s.zeroLiftDrag = 0.009f;
            s.control = p.control;
            s.controlSign = p.control == AeroSurface::Control::Roll ? -float(side) : 1.0f; // right roll: left aileron down
            s.maxDeflection = 0.25f;
            s.effectiveness = 0.4f;
            const int x0 = side < 0 ? L::cx - int(p.to) : L::cx + int(p.from);
            s.voxelMin = {x0, L::wingY, wingZ};
            s.voxelMax = {x0 + int(p.to - p.from), L::wingY + 6, wingZ + L::chord};
            spec.surfaces.push_back(s);
        }
    }
    {
        AeroSurface s;
        s.name = "stabilizer";
        s.position = local(float(L::cx), 17.5f, 76.5f);
        s.normal = {0, 1, 0};
        s.span = {1, 0, 0};
        s.area = tailArea;
        s.aspectRatio = tailAR;
        s.incidence = tailIncidence;
        s.zeroLiftDrag = 0.01f;
        s.control = AeroSurface::Control::Pitch;
        s.controlSign = -1.0f; // pull: elevator up, tail pushed down
        s.maxDeflection = 0.4f;
        s.effectiveness = 0.45f;
        s.inDownwash = true;
        s.inPropWash = true;
        s.voxelMin = {L::cx - 17, 16, 70};
        s.voxelMax = {L::cx + 17, 19, 82};
        spec.surfaces.push_back(s);
    }
    {
        AeroSurface s;
        s.name = "fin";
        s.position = local(float(L::cx), 22.5f, 76.0f);
        s.normal = {-1, 0, 0};
        s.span = {0, 1, 0};
        s.area = finArea;
        s.aspectRatio = finAR;
        s.incidence = 0.0f;
        s.zeroLiftDrag = 0.01f;
        s.control = AeroSurface::Control::Yaw;
        s.controlSign = 1.0f; // right rudder: fin pushed left, nose right
        s.maxDeflection = 0.4f;
        s.effectiveness = 0.45f;
        s.inPropWash = true;
        s.voxelMin = {L::cx - 1, 17, 64};
        s.voxelMax = {L::cx + 1, 29, 84};
        spec.surfaces.push_back(s);
    }

    spec.thrustPoint = local(float(L::cx), 13.0f, 2.0f);
    spec.engineMin = {L::cx - 3, 10, 5};
    spec.engineMax = {L::cx + 3, 17, 16};
    spec.dragPoint = local(float(L::cx), 13.0f, com.z + 6.0f); // a little behind the CoM: weathervanes
    spec.bodyDragArea = {2.8f, 3.0f, 0.36f};
    spec.cruiseSpeed = cruise;

    // Wheels: static load shared by lever arms, springs sized for 10 cm of sag, 60% of critical damping.
    const float xMain = (float(gearZ) - com.z) * vs, xNose = (com.z - float(L::noseGearZ)) * vs;
    const float noseLoad = weight * xMain / (xMain + xNose), mainLoad = (weight - noseLoad) * 0.5f;
    auto addWheel = [&](float x, float z, float load, bool steers, bool brakes) {
        AirplaneWheel w;
        w.attach = local(x, 6.0f, z);
        w.length = 0.6f + 0.15f; // tire bottom is 0.6 m below the attach point, plus 15 cm of travel
        w.stiffness = load / 0.12f;
        w.damping = 2.0f * 0.6f * std::sqrt(w.stiffness * load / kGravity);
        w.steers = steers;
        w.brakes = brakes;
        spec.wheels.push_back(w);
    };
    addWheel(float(L::cx), float(L::noseGearZ) + 0.5f, noseLoad, true, false);
    addWheel(float(L::cx - 18), float(gearZ) + 0.5f, mainLoad, false, true);
    addWheel(float(L::cx + 18), float(gearZ) + 0.5f, mainLoad, false, true);

    return {std::move(o), std::move(spec)};
}

// --- Flight model ------------------------------------------------------------------------------

Airplane::Airplane(AirplaneSpec spec) : m_spec(std::move(spec)) {}

void Airplane::attach(Scene& scene, VoxelObject& object) {
    auto& ph = scene.physics();
    if (object.physicsBody == kInvalidBody) return;
    ph.setMass(object.physicsBody, m_spec.mass);
    ph.setDamping(object.physicsBody, 0.0f, 0.05f); // the aerodynamics provide the drag
    ph.setAllowSleeping(object.physicsBody, false);
    ph.setFriction(object.physicsBody, 0.5f);
    // Sweeping hundreds of boxes every step costs milliseconds; the hull is thick enough not to tunnel
    // through terrain at flying speeds, and the ground-height guard catches the rest.
    ph.setContinuousCollision(object.physicsBody, false);
    m_fullSolidCount = object.solidCount();
    m_massVersion = object.contentVersion();
    m_surfaceFull.clear();
    for (const AeroSurface& s : m_spec.surfaces) m_surfaceFull.push_back(countSolid(object, s.voxelMin, s.voxelMax));
    m_surfaceHealth.assign(m_spec.surfaces.size(), 1.0f);
    m_engineFull = countSolid(object, m_spec.engineMin, m_spec.engineMax);
    m_engineHealth = 1.0f;
    m_hasPrev = false;
    m_actual = controls;
}

void Airplane::updateDamage(Scene& scene, VoxelObject& object) {
    if (object.contentVersion() == m_massVersion || object.physicsBody == kInvalidBody) return;
    m_massVersion = object.contentVersion();
    // The shape change recomputed the mass from voxel densities: scale it back to the airplane's.
    const float left = m_fullSolidCount ? float(object.solidCount()) / float(m_fullSolidCount) : 1.0f;
    scene.physics().setMass(object.physicsBody, m_spec.mass * std::max(left, 0.05f));
    scene.physics().setDamping(object.physicsBody, 0.0f, 0.05f);
    scene.physics().setAllowSleeping(object.physicsBody, false);
    scene.physics().setContinuousCollision(object.physicsBody, false);
    for (size_t i = 0; i < m_spec.surfaces.size(); ++i) {
        const AeroSurface& s = m_spec.surfaces[i];
        m_surfaceHealth[i] = m_surfaceFull[i] ? float(countSolid(object, s.voxelMin, s.voxelMax)) / float(m_surfaceFull[i]) : 1.0f;
    }
    m_engineHealth = m_engineFull ? float(countSolid(object, m_spec.engineMin, m_spec.engineMax)) / float(m_engineFull) : 1.0f;
}

// Lift + drag on one surface, in body space. Returns the surface's angle of attack.
float Airplane::surfaceForce(const AeroSurface& s, float deflection, float flapShift, float bodyAlpha, glm::vec3 air,
                             float rho, glm::vec3& force) const {
    force = glm::vec3(0.0f);
    air -= s.span * glm::dot(air, s.span); // spanwise flow makes no lift
    const float speed = glm::length(air);
    if (speed < 0.5f) return 0.0f;
    const glm::vec3 flow = air / speed;    // direction the air moves, relative to the airplane
    const glm::vec3 chord = glm::cross(s.normal, s.span);
    float alpha = std::atan2(glm::dot(flow, s.normal), -glm::dot(flow, chord));
    if (s.inDownwash) alpha -= m_spec.downwash * std::clamp(bodyAlpha, -0.3f, 0.3f);

    const float shift = s.effectiveness * deflection + flapShift;
    const float a = alpha + s.incidence + shift;
    const float slope = liftSlope(s.aspectRatio);
    // Flaps and control surfaces raise the maximum lift: the stall moves by part of their shift.
    const float stallPos = s.stallAngle + std::max(0.0f, 0.6f * shift);
    const float stallNeg = -s.stallAngle + std::min(0.0f, 0.6f * shift);
    const float aLin = std::clamp(a, stallNeg, stallPos);
    const float clLin = slope * aLin;
    const float cdLin = s.zeroLiftDrag + clLin * clLin / (kPi * 0.8f * s.aspectRatio);
    // Past the stall: blend over 8 degrees into a flat plate.
    const float over = a > stallPos ? a - stallPos : a < stallNeg ? stallNeg - a : 0.0f;
    const float t = smooth01(0.0f, 0.14f, over);
    const float clPlate = 0.95f * std::sin(2.0f * a), cdPlate = s.zeroLiftDrag + 1.8f * std::sin(a) * std::sin(a);
    const float cl = glm::mix(clLin, clPlate, t), cd = glm::mix(cdLin, cdPlate, t) + (s.control == AeroSurface::Control::Flap ? flapShift / std::max(m_spec.flapShift, 1e-3f) * m_spec.flapDrag : 0.0f);

    const float q = 0.5f * rho * speed * speed * s.area;
    const glm::vec3 liftDir = glm::normalize(glm::cross(flow, s.span));
    force = q * (cl * liftDir + cd * flow);
    return a - shift; // the surface's own angle (with incidence), without the control shift
}

AirplaneControls Airplane::steer(glm::quat rot, glm::vec3 w, float bodyAlpha, float dt) {
    const Instructor& k = instructor;
    AirplaneControls c;
    const glm::vec3 d = glm::normalize(glm::inverse(rot) * *aim); // target direction in body space (-Z = nose)
    const float off = std::acos(std::clamp(-d.z, -1.0f, 1.0f));   // angle between the nose and the target
    // Pitch: pull or push the target onto the nose in the body's vertical plane.
    const float pitchErr = std::atan2(d.y, std::max(-d.z, 0.05f));
    // Yaw: rudder brings small sideways errors in (big ones are the bank's job).
    const float yawErr = std::atan2(d.x, std::max(-d.z, 0.05f));
    // Roll. Small and medium errors: a coordinated turn, banked in proportion to the heading error
    // between the nose and the aim (world horizontal plane), level wings when the heading matches.
    // Big errors: bank so the target is straight "up" from the cockpit, then pull.
    const glm::vec3 upLocal = glm::inverse(rot) * glm::vec3(0, 1, 0);
    const float levelErr = std::atan2(upLocal.x, upLocal.y); // world up leans to the left wing when banked right
    const float bank = -levelErr;                             // + = right wing down
    const glm::vec3 noseW = rot * glm::vec3(0, 0, -1), aimW = glm::normalize(*aim);
    const glm::vec2 nf(noseW.x, noseW.z), af(aimW.x, aimW.z);
    float headingErr = 0.0f;                                  // + = aim is to the right
    if (glm::dot(nf, nf) > 1e-4f && glm::dot(af, af) > 1e-4f)
        headingErr = std::atan2(nf.x * af.y - nf.y * af.x, glm::dot(nf, af));
    // Heading means little when the nose or the aim points nearly straight up or down.
    const float flat = std::min(glm::length(nf), glm::length(af));
    float turnBank = std::clamp(k.bankPerHeading * headingErr * smooth01(0.1f, 0.4f, flat), -k.maxBank, k.maxBank);
    float bankErr = std::atan2(d.x, std::abs(d.y) < 1e-3f && d.x == 0.0f ? 1.0f : d.y);
    if (d.y < 0.0f && off < 0.6f) bankErr = std::atan2(d.x, 0.35f); // no rolling inverted for small dives
    const float maxBank = off > 1.6f ? 1.6f : k.maxBank;
    const float overhead = std::clamp(bank + bankErr, -maxBank, maxBank);
    const float big = smooth01(0.5f, 1.0f, off);
    const float rollErr = glm::mix(turnBank, overhead, big) - bank;
    const float far = std::min(1.0f, std::abs(turnBank) / 0.3f + big); // how much the bank does the turning
    // The aim commands the nose (not the flight path): near the target an integral term learns the
    // steady stick and rudder that keep the nose exactly on it (trim, power, angle of attack).
    const bool near = off < 0.06f;
    const float leak = near ? 1.0f : std::exp(-dt * 2.0f);
    m_pitchTrim = std::clamp(m_pitchTrim * leak + (near ? k.trimRate * k.pitchGain * pitchErr * dt : 0.0f), -0.4f, 0.4f);
    m_yawTrim = std::clamp(m_yawTrim * leak + (near ? k.trimRate * k.yawGain * yawErr * dt : 0.0f), -0.3f, 0.3f);
    c.pitch = std::clamp(k.pitchGain * pitchErr + m_pitchTrim - k.pitchDamping * w.x, -1.0f, 1.0f);
    // Ease off near the stall (the instructor never pulls it into a stall on its own).
    c.pitch = std::min(c.pitch, (k.maxAlpha - bodyAlpha) * 8.0f);
    c.roll = std::clamp(k.rollGain * rollErr - k.rollDamping * -w.z, -1.0f, 1.0f); // body +Z spin = roll left
    c.yaw = std::clamp(k.yawGain * yawErr * (1.0f - 0.7f * far) + m_yawTrim + k.yawDamping * -(-w.y), -1.0f, 1.0f);
    return c;
}

void Airplane::fixedUpdate(Scene& scene, VoxelObject& object, float dt, const GroundHeightFn& groundHeight) {
    if (object.physicsBody == kInvalidBody || dt <= 0.0f) return;
    auto& ph = scene.physics();
    const BodyHandle body = object.physicsBody;
    updateDamage(scene, object);

    // Stick and rudder: the pilot's, or the mouse-aim instructor's on axes the pilot isn't holding.
    AirplaneControls in = controls;
    if (aim) {
        const glm::vec3 wLocal = glm::inverse(object.rotation) * ph.angularVelocity(object.physicsBody);
        const glm::vec3 airBody = glm::inverse(object.rotation) * -ph.linearVelocity(object.physicsBody);
        const float alpha = glm::length(airBody) > 5.0f ? std::atan2(airBody.y, airBody.z) : 0.0f;
        const AirplaneControls auto_ = steer(object.rotation, wLocal, alpha, dt);
        if (std::abs(in.pitch) < 0.01f) in.pitch = auto_.pitch;
        if (std::abs(in.roll) < 0.01f) in.roll = auto_.roll;
        if (std::abs(in.yaw) < 0.01f) in.yaw = auto_.yaw;
    }
    m_inputs = in;

    // Control surfaces move at a finite rate; throttle and flaps more slowly.
    const float rate = 4.0f * dt;
    m_actual.pitch = moveTowards(m_actual.pitch, std::clamp(in.pitch, -1.0f, 1.0f), rate);
    m_actual.roll = moveTowards(m_actual.roll, std::clamp(in.roll, -1.0f, 1.0f), rate);
    m_actual.yaw = moveTowards(m_actual.yaw, std::clamp(in.yaw, -1.0f, 1.0f), rate);
    m_actual.throttle = moveTowards(m_actual.throttle, std::clamp(controls.throttle, 0.0f, 1.0f), 0.8f * dt);
    m_actual.flaps = moveTowards(m_actual.flaps, std::clamp(controls.flaps, 0.0f, 1.0f), 0.4f * dt);
    m_actual.brakes = controls.brakes;

    const glm::quat rot = object.rotation;
    const glm::quat inv = glm::inverse(rot);
    const glm::vec3 pos = object.position;
    const glm::vec3 com = ph.centerOfMass(body);
    const glm::vec3 vel = ph.linearVelocity(body);
    const float rho = airDensity(com.y);
    const glm::vec3 fwd = rot * glm::vec3(0, 0, -1), up = rot * glm::vec3(0, 1, 0);

    // Body angle of attack and sideslip from the air at the center of mass.
    const glm::vec3 airBody = inv * -vel;
    const float speed = glm::length(vel);
    const float bodyAlpha = speed > 1.0f ? std::atan2(airBody.y, airBody.z) : 0.0f;
    const float sideslip = speed > 1.0f ? std::asin(std::clamp(-airBody.x / speed, -1.0f, 1.0f)) : 0.0f;

    // Thrust: constant power through the propeller, capped by static thrust; thinner air, less power.
    const float power = m_spec.enginePower * (rho / 1.225f) * m_engineHealth;
    const float axial = std::max(glm::dot(vel, fwd), 0.0f);
    const float thrust = m_actual.throttle * std::min(m_spec.staticThrust * (rho / 1.225f) * m_engineHealth,
                                                      m_spec.propEfficiency * power / std::max(axial, 1.0f));
    ph.addForce(body, fwd * thrust, pos + rot * m_spec.thrustPoint);
    // Slipstream: faster than the airplane by an amount that shrinks as airspeed builds.
    const float wash = m_spec.propWashSpeed * std::sqrt(m_actual.throttle) * m_engineHealth * std::max(0.0f, 1.0f - axial / 60.0f);

    float liftUp = 0.0f, wingHealthSum = 0.0f, wingCount = 0.0f;
    bool stalled = false;
    for (size_t i = 0; i < m_spec.surfaces.size(); ++i) {
        const AeroSurface& s = m_spec.surfaces[i];
        const float health = m_surfaceHealth.empty() ? 1.0f : m_surfaceHealth[i];
        if (s.control == AeroSurface::Control::Flap || s.control == AeroSurface::Control::Roll) {
            wingHealthSum += health;
            wingCount += 1.0f;
        }
        if (health < 0.02f) continue;
        const glm::vec3 point = pos + rot * s.position;
        glm::vec3 air = inv * -ph.pointVelocity(body, point);
        if (s.inPropWash) air += glm::vec3(0, 0, wash);
        float input = 0.0f;
        switch (s.control) {
            case AeroSurface::Control::Pitch: input = m_actual.pitch; break;
            case AeroSurface::Control::Roll: input = m_actual.roll; break;
            case AeroSurface::Control::Yaw: input = m_actual.yaw; break;
            default: break;
        }
        const float flap = s.control == AeroSurface::Control::Flap ? m_actual.flaps * m_spec.flapShift : 0.0f;
        glm::vec3 f;
        const float alpha = surfaceForce(s, input * s.controlSign * s.maxDeflection, flap, bodyAlpha, air, rho, f);
        f *= health;
        if ((s.control == AeroSurface::Control::Flap || s.control == AeroSurface::Control::Roll) &&
            std::abs(alpha) > s.stallAngle && glm::length(air) > 5.0f)
            stalled = true;
        const glm::vec3 fw = rot * f;
        liftUp += fw.y;
        ph.addForce(body, fw, point);
    }

    // Fuselage drag, per body axis.
    const glm::vec3 dragPoint = pos + rot * m_spec.dragPoint;
    const glm::vec3 airAtDrag = inv * -ph.pointVelocity(body, dragPoint);
    const glm::vec3 drag = 0.5f * rho * m_spec.bodyDragArea * glm::abs(airAtDrag) * airAtDrag;
    ph.addForce(body, rot * drag, dragPoint);

    wheels(scene, object, dt, groundHeight);

    // Telemetry.
    AirplaneTelemetry& t = m_telemetry;
    t.airspeed = speed;
    t.groundSpeed = glm::length(glm::vec2(vel.x, vel.z));
    t.altitude = com.y;
    t.verticalSpeed = vel.y;
    t.velocity = vel;
    t.angleOfAttack = bodyAlpha;
    t.sideslip = sideslip;
    t.thrust = thrust;
    t.lift = liftUp;
    t.airDensity = rho;
    t.heading = std::atan2(fwd.x, -fwd.z);
    if (t.heading < 0.0f) t.heading += 2.0f * kPi;
    t.pitch = std::asin(std::clamp(fwd.y, -1.0f, 1.0f));
    const glm::vec3 flatRight = glm::normalize(glm::cross(fwd, glm::vec3(0, 1, 0)) + glm::vec3(1e-6f, 0, 0));
    t.bank = std::atan2(glm::dot(up, flatRight), glm::dot(up, glm::cross(flatRight, fwd))); // + = right wing down
    t.stalled = stalled;
    t.engineHealth = m_engineHealth;
    t.wingHealth = wingCount > 0.0f ? wingHealthSum / wingCount : 1.0f;
    t.heightAboveGround = groundHeight ? com.y - groundHeight(com.x, com.z) : com.y;
    if (m_hasPrev) {
        const glm::vec3 accel = (vel - m_prevVelocity) / dt;
        t.gLoad = glm::dot(accel + glm::vec3(0, kGravity, 0), up) / kGravity;
        // Crash: a sudden loss of speed far beyond what the air could do.
        const float lost = glm::length(vel - m_prevVelocity) - kGravity * dt * 2.0f;
        m_crashCooldown = std::max(0.0f, m_crashCooldown - dt);
        if (lost > crashSpeed && crashDamage && m_crashCooldown <= 0.0f) {
            t.lastImpact = lost;
            m_crashCooldown = 0.5f;
            // Blast where the airplane was heading into: its front, along the old velocity.
            const glm::vec3 dir = glm::length(m_prevVelocity) > 1.0f ? glm::normalize(m_prevVelocity) : -up;
            const glm::vec3 at = com + dir * 2.5f;
            const float radius = std::clamp(lost * 0.06f, 0.8f, 3.0f), strength = std::clamp(lost / 30.0f, 0.3f, 1.5f);
            log::info("Airplane crash: lost ", lost, " m/s, blast r=", radius, " strength ", strength);
            scene.explode(at, radius, strength);
            updateDamage(scene, object);
        }
    }
    m_prevVelocity = vel;
    m_hasPrev = true;

    // Never sink through the ground where voxels haven't streamed in yet.
    if (groundHeight) {
        const float g = groundHeight(com.x, com.z);
        if (com.y < g - 0.3f) {
            ph.setTransform(body, pos + glm::vec3(0, g - 0.3f - com.y, 0), rot);
            if (vel.y < 0.0f) ph.addImpulse(body, glm::vec3(0, -vel.y * ph.mass(body), 0));
        }
    }
}

void Airplane::wheels(Scene& scene, VoxelObject& object, float dt, const GroundHeightFn& groundHeight) {
    auto& ph = scene.physics();
    const BodyHandle body = object.physicsBody;
    const glm::quat rot = object.rotation;
    const glm::vec3 pos = object.position;
    const glm::vec3 down = rot * glm::vec3(0, -1, 0), fwd = rot * glm::vec3(0, 0, -1);
    const float speed = glm::length(ph.linearVelocity(body));
    int contacts = 0;
    for (const AirplaneWheel& w : m_spec.wheels) {
        const glm::vec3 attach = pos + rot * w.attach;
        float dist = w.length;
        bool hit = false;
        if (auto h = scene.raycast(attach, down, w.length, &object)) {
            dist = h->hit.distance;
            hit = true;
        }
        if (groundHeight && down.y < -0.3f) {
            const float above = attach.y - groundHeight(attach.x, attach.z);
            const float d = above / -down.y;
            if (d < dist) {
                dist = std::max(d, 0.0f);
                hit = true;
            }
        }
        if (!hit) continue;
        ++contacts;
        const glm::vec3 contact = attach + down * dist;
        const glm::vec3 v = ph.pointVelocity(body, contact);
        const float compression = w.length - dist;
        const float load = std::max(0.0f, w.stiffness * compression + w.damping * glm::dot(v, down));
        ph.addForce(body, -down * load, contact);

        // Tire friction in the ground plane: rolling along the wheel, gripping across it.
        float steer = 0.0f;
        if (w.steers) steer = -m_actual.yaw * m_spec.maxNoseSteer * std::clamp(1.0f - speed / 30.0f, 0.15f, 1.0f);
        const glm::vec3 wheelFwd = glm::angleAxis(steer, -down) * fwd;
        glm::vec3 along = wheelFwd + down * glm::dot(wheelFwd, down);
        if (glm::dot(along, along) < 1e-6f) continue;
        along = glm::normalize(along);
        const glm::vec3 across = glm::normalize(glm::cross(along, down));
        const float massShare = load / kGravity;
        const float vAlong = glm::dot(v, along), vAcross = glm::dot(v, across);
        // Velocity-cancelling forces with the load's share of the mass, capped by friction.
        const float side = std::clamp(-vAcross * massShare / dt * 0.3f, -0.9f * load, 0.9f * load);
        const float rollResist = 0.015f * load + (w.brakes && m_actual.brakes ? 0.7f * load : 0.0f);
        const float roll = std::clamp(-vAlong * massShare / dt * 0.3f, -rollResist, rollResist);
        ph.addForce(body, across * side + along * roll, contact);
    }
    m_telemetry.wheelsOnGround = contacts;
}

} // namespace voxel
