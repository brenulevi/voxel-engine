// Headless flight-model checks: no window, just the Scene, Jolt and the airplane.
//   flighttest            all scenarios
//   flighttest <name>     one of: trim, takeoff, stall, roll, rolls, inverted, barrel, invaim, track, settle, drag, keys, rollclimb, rollfeel, damage, aim, turn, climb
//                         (PILOT_GAINS="turnGain=2,rollGain=1.8" overrides pilot gains for tuning)
//   flighttest ballistics | lead | gunnery | dogfight | hit | mp | flightcheck    guns (only when named; LOG_HITS=1 logs every hit)
//   flighttest teardown   a scene without its ground plane is destroyed cleanly
#include "MouseAimPilot.h"
#include "combat/Combat.h"
#include "vehicles/Airplane.h"
#include "world/Effects.h"
#include "net/FlightCheck.h"
#include <algorithm>
#include <chrono>
#include <optional>
#include "voxel/world/Scene.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include <glm/gtc/quaternion.hpp>

using namespace voxel;
using namespace game;

namespace {

struct Sim {
    Scene scene;
    VoxelObject* plane = nullptr;
    std::unique_ptr<Airplane> airplane;
    std::optional<glm::vec3> aim; // when set, the game's mouse-aim pilot flies towards it
    MouseAimPilot pilot;
    float keyRoll = 0.0f, keyPitch = 0.0f, keyYaw = 0.0f; // held keys (pitch + = pull), flown by the pilot
    bool keyboard = false;                // keyboard flying (no aim): the pilot's flyKeys
    float t = 0.0f;
    double stepMs = 0.0;
    int steps = 0;

    Sim(glm::vec3 pos, float speed, float throttle) {
        AirplaneModel m = buildTrainerAirplane();
        airplane = std::make_unique<Airplane>(m.spec);
        m.object.position = pos;
        const glm::vec3 fwd = m.object.rotation * glm::vec3(0, 0, -1);
        plane = &scene.add(std::move(m.object), BodyType::Dynamic, fwd * speed);
        airplane->attach(scene, *plane);
        const auto ps = scene.physics().stats();
        std::printf("shape: %d chunks, %d boxes, built in %.2f ms\n", ps.lastShapeChunks, ps.lastShapeBoxes, ps.lastShapeBuildMs);
        airplane->controls.throttle = throttle;
        if (const char* v = std::getenv("PILOT_MAXG")) pilot.gains.maxG = float(std::atof(v));
        tuneGains(pilot);
    }
    // PILOT_GAINS="turnGain=2.0,rollGain=1.8" overrides pilot gains (for tuning runs).
    static void tuneGains(MouseAimPilot& p) {
        const char* e = std::getenv("PILOT_GAINS");
        if (!e) return;
        auto& g = p.gains;
        const std::pair<const char*, float*> names[] = {
            {"turnGain", &g.turnGain}, {"rateDamping", &g.rateDamping}, {"sideDamping", &g.sideDamping}, {"aimLead", &g.aimLead},
            {"sideGainNear", &g.sideGainNear}, {"sideNear", &g.sideNear}, {"sideFar", &g.sideFar}, {"maxG", &g.maxG},
            {"jerk", &g.jerk}, {"maxAlpha", &g.maxAlpha}, {"alphaGain", &g.alphaGain}, {"rateGain", &g.rateGain}, {"rateFeedForward", &g.rateFeedForward}, {"rateIntegral", &g.rateIntegral},
            {"rollGain", &g.rollGain}, {"rollDamping", &g.rollDamping}, {"slipGain", &g.slipGain}, {"yawGain", &g.yawGain},
            {"fineStart", &g.fineStart}, {"fineEnd", &g.fineEnd}, {"yawDamping", &g.yawDamping}, {"slipGiveway", &g.slipGiveway}, {"yawTrimRate", &g.yawTrimRate},
            {"keyIn", &g.keyIn}, {"keyOut", &g.keyOut}, {"keyRollRate", &g.keyRollRate}, {"keyRollFeedForward", &g.keyRollFeedForward}, {"keyRollGain", &g.keyRollGain},
            {"rollStopLead", &g.rollStopLead}, {"bankIntegral", &g.bankIntegral}, {"keyLevelBank", &g.keyLevelBank},
            {"starvedG", &g.starvedG}, {"starvedOff", &g.starvedOff}, {"heightGiveway", &g.heightGiveway}};
        std::string s(e);
        for (size_t at = 0; at < s.size();) {
            size_t end = s.find(',', at);
            if (end == std::string::npos) end = s.size();
            const std::string item = s.substr(at, end - at);
            const size_t eq = item.find('=');
            bool found = false;
            for (const auto& [n, ptr] : names)
                if (eq != std::string::npos && item.substr(0, eq) == n) *ptr = float(std::atof(item.c_str() + eq + 1)), found = true;
            if (!found) std::fprintf(stderr, "PILOT_GAINS: unknown '%s'\n", item.c_str());
            at = end + 1;
        }
    }
    void run(float seconds, const std::function<void(Sim&)>& pilot, float logEvery = 2.0f) {
        const float dt = 1.0f / 60.0f;
        float nextLog = t;
        for (float end = t + seconds; t < end; t += dt) {
            if (pilot) pilot(*this);
            if (aim || keyboard) {
                auto& ph = scene.physics();
                MouseAimPilot::State st;
                st.rotation = plane->rotation;
                st.angularVelocity = glm::inverse(plane->rotation) * ph.angularVelocity(plane->physicsBody);
                st.velocity = ph.linearVelocity(plane->physicsBody);
                // As the game: the keys go to the pilot, which flies the axes they hold (the aim, as
                // the game's camera, stays where it was: let go, the airplane goes back to it).
                const MouseAimPilot::Manual keys{.pitch = keyPitch, .roll = keyRoll, .yaw = keyYaw};
                const AirplaneControls c = keyboard ? this->pilot.flyKeys(st, dt, keys) : this->pilot.fly(st, *aim, dt, keys);
                airplane->controls.pitch = c.pitch;
                airplane->controls.roll = c.roll;
                airplane->controls.yaw = c.yaw;
            }
            airplane->fixedUpdate(scene, *plane, dt, [](float, float) { return 0.0f; });
            scene.fixedUpdate(dt);
            stepMs += scene.physics().stats().lastStepMs;
            ++steps;
            if (t >= nextLog) {
                log();
                nextLog += logEvery;
            }
        }
    }
    void log() const {
        const auto& tm = airplane->telemetry();
        std::printf("[step %.2f ms] ", steps ? stepMs / steps : 0.0);
        if (aim) { // how far the nose is from the aim
            const glm::vec3 nose = plane->rotation * glm::vec3(0, 0, -1);
            std::printf("noseErr=%5.2f (pitch %5.2f yaw %5.2f roll %6.1f trim %5.2f hold %d push %d) ", glm::degrees(std::acos(glm::clamp(glm::dot(nose, glm::normalize(*aim)), -1.0f, 1.0f))),
                        glm::degrees(pilot.lastPitchError), glm::degrees(pilot.lastYawError), glm::degrees(pilot.lastRollError), pilot.lastPitchTrim, pilot.holdingBank(), pilot.lastPushing);
        }
        const_cast<Sim*>(this)->stepMs = 0.0;
        const_cast<Sim*>(this)->steps = 0;
        std::printf("t=%5.1f spd=%5.1f alt=%7.1f vs=%6.1f aoa=%5.1f pitch=%6.1f bank=%6.1f hdg=%5.1f thr=%4.0f g=%4.2f "
                    "wheels=%d%s\n",
                    t, tm.airspeed, tm.altitude, tm.verticalSpeed, glm::degrees(tm.angleOfAttack), glm::degrees(tm.pitch),
                    glm::degrees(tm.bank), glm::degrees(tm.heading), tm.thrust, tm.gLoad, tm.wheelsOnGround,
                    tm.stalled ? " STALL" : "");
    }
};

void trim() {
    std::puts("== trim: 50 m/s, 300 m, hands off, 70% throttle ==");
    Sim s({0, 300, 0}, 50.0f, 0.7f);
    s.run(60.0f, nullptr, 4.0f);
}

void takeoff() {
    std::puts("== takeoff: full throttle from rest, rotate at 28 m/s ==");
    Sim s({0, 1.62f, 0}, 0.0f, 0.0f);
    s.run(1.0f, nullptr, 0.5f); // settle on the gear
    bool rotated = false;
    s.run(40.0f, [&](Sim& x) {
        x.airplane->controls.throttle = 1.0f;
        const float spd = x.airplane->telemetry().airspeed;
        if (spd > 28.0f) rotated = true;
        x.airplane->controls.pitch = rotated ? (x.airplane->telemetry().pitch < glm::radians(8.0f) ? 0.5f : 0.0f) : 0.0f;
    }, 1.0f);
}

void stall() {
    std::puts("== stall: idle, hold full back stick ==");
    Sim s({0, 800, 0}, 45.0f, 0.0f);
    s.run(25.0f, [](Sim& x) { x.airplane->controls.pitch = 1.0f; }, 1.0f);
    std::puts("-- release, add power (recovery) --");
    s.run(15.0f, [](Sim& x) { x.airplane->controls.pitch = 0.0f; x.airplane->controls.throttle = 1.0f; }, 1.0f);
}

void roll() {
    std::puts("== roll: full right aileron 0.6 s, then hold 30 deg bank turn ==");
    Sim s({0, 500, 0}, 50.0f, 0.75f);
    s.run(0.6f, [](Sim& x) { x.airplane->controls.roll = 1.0f; }, 0.2f);
    s.run(30.0f, [](Sim& x) {
        const auto& tm = x.airplane->telemetry();
        x.airplane->controls.roll = glm::clamp((glm::radians(30.0f) - tm.bank) * 2.0f, -1.0f, 1.0f);
        x.airplane->controls.pitch = glm::clamp(-tm.verticalSpeed * 0.1f, -1.0f, 1.0f);
    }, 2.0f);
}

// Full aileron rolls: hold the roll key for 8 s, first stick only, then with mouse aim filling
// pitch and rudder (the key overrides its roll). Counts how far the airplane rolled.
void rolls() {
    for (int withAim = 0; withAim < 2; ++withAim) {
        std::printf("== rolls: full right roll for 8 s, %s ==\n", withAim ? "mouse aim on (aim straight ahead)" : "stick only");
        Sim s({0, 800, 0}, 60.0f, 0.9f);
        if (withAim) s.aim = s.plane->rotation * glm::vec3(0, 0, -1);
        float rolled = 0.0f;
        s.run(8.0f, [&](Sim& x) {
            if (withAim) x.keyRoll = 1.0f;
            else x.airplane->controls.roll = 1.0f;
            rolled += -(glm::inverse(x.plane->rotation) * x.scene.physics().angularVelocity(x.plane->physicsBody)).z / 60.0f;
        }, 1.0f);
        std::printf("rolled %.0f deg in 8 s (%.1f full rolls)\n", glm::degrees(rolled), glm::degrees(rolled) / 360.0f);
        s.keyRoll = 0.0f;
        s.run(6.0f, [](Sim& x) { x.airplane->controls.roll = 0.0f; }, 1.0f);
    }
}

// Inverted: mouse aim on, roll by hand to upside down, let go: it should stay inverted and level.
void inverted() {
    std::puts("== inverted: mouse aim on, roll right by hand to 180 deg, let go, hold 15 s ==");
    Sim s({0, 800, 0}, 65.0f, 0.9f);
    s.aim = s.plane->rotation * glm::vec3(0, 0, -1);
    s.run(1.0f, nullptr, 1.0f);
    s.keyRoll = 1.0f;
    s.run(8.0f, [](Sim& x) {
        if (std::abs(x.airplane->telemetry().bank) > glm::radians(172.0f)) x.keyRoll = 0.0f;
        if (x.keyRoll == 0.0f && x.t > 0) return;
    }, 1.0f);
    s.keyRoll = 0.0f;
    std::puts("-- held inverted --");
    s.run(15.0f, nullptr, 1.0f);
}

// Inverted, then the aim moves 35 deg towards the ground (above the canopy): it should just pull
// (a split-S like dive), not roll upright first. Then 25 deg towards the sky: push, stay inverted.
void invertedAim() {
    std::puts("== inverted aim: roll inverted by hand, then aim 35 deg down (pull), then 10 deg up (push) ==");
    Sim s({0, 1200, 0}, 70.0f, 0.9f);
    s.aim = s.plane->rotation * glm::vec3(0, 0, -1);
    s.keyRoll = 1.0f;
    s.run(6.0f, [](Sim& x) { if (std::abs(x.airplane->telemetry().bank) > glm::radians(172.0f)) x.keyRoll = 0.0f; }, 1.0f);
    s.keyRoll = 0.0f;
    s.run(3.0f, nullptr, 1.0f);
    auto dir = [](float pitchDeg) { const float p = glm::radians(pitchDeg); return glm::vec3(0.0f, std::sin(p), -std::cos(p)); };
    std::puts("-- aim 35 deg down --");
    s.aim = dir(-35);
    float minAbsBank = 3.2f;
    bool arrived = false;
    s.run(5.0f, [&](Sim& x) {
        // (until the nose gets there: then it may well roll upright, as a pilot would in the dive)
        if (glm::dot(x.plane->rotation * glm::vec3(0, 0, -1), glm::normalize(*x.aim)) > std::cos(glm::radians(5.0f))) arrived = true;
        if (!arrived)
            minAbsBank = std::min(minAbsBank, std::abs(x.airplane->telemetry().bank));
        if (std::getenv("INVAIM_TRACE") && int(std::round(x.t * 60.0f)) % 3 == 0)
            std::printf("  t=%5.2f bank=%6.1f pErr=%5.1f yErr=%5.1f rollErr=%6.1f push=%d nCmd=%5.2f g=%5.2f stick p=%5.2f r=%5.2f\n", x.t, glm::degrees(x.airplane->telemetry().bank),
                        glm::degrees(x.pilot.lastPitchError), glm::degrees(x.pilot.lastYawError), glm::degrees(x.pilot.lastRollError), x.pilot.lastPushing,
                        x.pilot.lastLoad, x.airplane->telemetry().gLoad, x.airplane->controls.pitch, x.airplane->controls.roll);
    }, 0.5f);
    std::printf("closest to upright while pulling down to it: %.0f deg of bank (180 = stayed inverted)\n", glm::degrees(minAbsBank));
    std::puts("-- aim 10 deg up --");
    s.aim = dir(10);
    s.run(10.0f, nullptr, 1.0f);
}

// Following a moving aim: it sweeps right on the horizon at 8.6 deg/s (a gentle steady turn, as when
// the player drags the mouse slowly). The bank should settle, not hunt.
void track(float climbDeg = 0.0f) {
    std::printf("== track: aim sweeps right at 0.15 rad/s, %.0f deg above the horizon, for 25 s ==\n", climbDeg);
    Sim s({0, 600, 0}, 55.0f, climbDeg > 0.0f ? 1.0f : 0.8f);
    const float el = glm::radians(climbDeg);
    float yaw = 0.0f, sum = 0.0f, sum2 = 0.0f, maxErr = 0.0f;
    int n = 0;
    s.aim = glm::vec3(0, std::sin(el), -std::cos(el));
    s.run(25.0f, [&](Sim& x) {
        yaw += 0.15f / 60.0f;
        x.aim = glm::vec3(std::sin(yaw) * std::cos(el), std::sin(el), -std::cos(yaw) * std::cos(el));
        if (x.t > 8.0f) {
            const float b = x.airplane->telemetry().bank;
            sum += b; sum2 += b * b; ++n;
            const glm::vec3 nose = x.plane->rotation * glm::vec3(0, 0, -1);
            maxErr = std::max(maxErr, std::acos(glm::clamp(glm::dot(nose, *x.aim), -1.0f, 1.0f)));
        }
    }, 1.0f);
    const float mean = sum / n;
    std::printf("bank after 8 s: mean %.1f deg, wobble (std dev) %.1f deg, nose off the aim up to %.1f deg\n",
                glm::degrees(mean), glm::degrees(std::sqrt(std::max(sum2 / n - mean * mean, 0.0f))), glm::degrees(maxErr));
}

// Mouse drags, as a player flies with War Thunder style mouse aim: the aim (the camera) moves in
// bursts (right, up, left, down, diagonal, a long slow drag, a drag the airplane cannot keep up
// with) and rests in between. Counts the elevator and aileron pumps (the stick swinging back and
// forth), the G swings and how far the nose trails the aim. DRAG_TRACE=1 prints every 0.1 s.
void drag() {
    std::puts("== drag: the aim moves in mouse-like bursts; stick pumps, G swings and nose lag ==");
    struct Seg { float until, right, up; }; // deg/s of aim motion until time `until`
    const Seg segs[] = {{1, 0, 0},    {2.5f, 40, 0}, {5, 0, 0},     {6, 0, 25},    {8, 0, 0},    {10, -60, 0},
                        {13, 0, 0},   {14, 0, -30},  {16, 0, 0},    {18, 30, 15},  {22, 0, 0},   {27, 15, 0},
                        {30, 0, 0},   {36, 35, 0},   {40, 0, 0},    {41, 10, -10}, {41.5f, -20, 20}, {44, 0, 0}};
    const bool trace = std::getenv("DRAG_TRACE") != nullptr;
    float worstLag = 0.0f;
    int totalPitchPumps = 0, totalRollPumps = 0, totalG = 0;
    for (float speed : {50.0f, 80.0f}) {
        Sim s({0, 1500, 0}, speed, speed > 60.0f ? 1.0f : 0.85f);
        float yaw = 0.0f, pitch = 0.0f;
        s.aim = glm::vec3(0, 0, -1);
        // Swings: a pump is a reversal of the signal by more than `min` since its last turning point.
        struct Swings {
            float min, hi = -1e9f, lo = 1e9f;
            int dir = 0, count = 0; // dir: +1 rising, -1 falling, 0 not yet moved by `min`
            void add(float v) {
                hi = std::max(hi, v);
                lo = std::min(lo, v);
                if (dir >= 0 && v < hi - min) { count += dir != 0; dir = -1; lo = v; }
                else if (dir <= 0 && v > lo + min) { count += dir != 0; dir = 1; hi = v; }
            }
        } pitchSw{0.12f}, rollSw{0.35f}, gSw{0.4f};
        float lagSum = 0.0f, lagMax = 0.0f;
        int n = 0;
        const float alt0 = s.plane->position.y;
        float minAlt = alt0;
        int stalledSteps = 0;
        // After each burst, in the rest that follows: how long until the nose is within 1 deg of the aim
        // (and stays 0.3 s), and how far it wanders off again after that (overshoot, rocking).
        float restStart = -1.0f, inSince = -1.0f, reacqSum = 0.0f, wander = 0.0f;
        int reacquired = 0, rests = 0;
        bool got = false;
        size_t seg = 0;
        s.run(44.0f, [&](Sim& x) {
            while (seg + 1 < std::size(segs) && x.t >= segs[seg].until) ++seg;
            yaw += glm::radians(segs[seg].right) / 60.0f;
            pitch = std::clamp(pitch + glm::radians(segs[seg].up) / 60.0f, glm::radians(-60.0f), glm::radians(60.0f));
            x.aim = glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch));
            const auto& tm = x.airplane->telemetry();
            if (x.t > 0.5f) {
                pitchSw.add(x.airplane->controls.pitch);
                rollSw.add(x.airplane->controls.roll);
                gSw.add(tm.gLoad);
            }
            const glm::vec3 nose = x.plane->rotation * glm::vec3(0, 0, -1);
            const float lag = std::acos(glm::clamp(glm::dot(nose, *x.aim), -1.0f, 1.0f));
            lagSum += lag; lagMax = std::max(lagMax, lag); ++n;
            minAlt = std::min(minAlt, x.plane->position.y);
            stalledSteps += tm.stalled;
            const bool resting = segs[seg].right == 0.0f && segs[seg].up == 0.0f && seg > 0;
            if (resting && restStart < 0.0f) { restStart = x.t; inSince = -1.0f; got = false; ++rests; }
            if (!resting) restStart = -1.0f;
            if (resting && !got) {
                if (lag > glm::radians(1.0f)) inSince = -1.0f;
                else if (inSince < 0.0f) inSince = x.t;
                else if (x.t - inSince > 0.3f) { got = true; ++reacquired; reacqSum += inSince - restStart; }
            } else if (resting) wander = std::max(wander, lag);
            if (trace && (std::getenv("DRAG_FINE") ? (x.t > std::atof(std::getenv("DRAG_FINE")) && x.t < std::atof(std::getenv("DRAG_FINE")) + 2.5f) : int(std::round(x.t * 60.0f)) % 6 == 0))
                std::printf("  t=%5.2f off=%5.1f stick p=%5.2f r=%5.2f y=%5.2f  g=%4.2f bank=%6.1f aoa=%5.1f spd=%4.1f%s\n", x.t,
                            glm::degrees(lag), x.airplane->controls.pitch, x.airplane->controls.roll, x.airplane->controls.yaw,
                            tm.gLoad, glm::degrees(tm.bank), glm::degrees(tm.angleOfAttack), tm.airspeed, tm.stalled ? " STALL" : "");
            if (trace && std::getenv("DRAG_FINE") && x.t > std::atof(std::getenv("DRAG_FINE")) && x.t < std::atof(std::getenv("DRAG_FINE")) + 2.5f) std::printf("      nCmd=%.2f trim=%.2f hold=%d push=%d rollErr=%.1f pErr=%.1f yErr=%.1f q=%.3f\n", x.pilot.lastLoad, x.pilot.lastPitchTrim, x.pilot.holdingBank(), x.pilot.lastPushing, glm::degrees(x.pilot.lastRollError), glm::degrees(x.pilot.lastPitchError), glm::degrees(x.pilot.lastYawError), (glm::inverse(x.plane->rotation) * x.scene.physics().angularVelocity(x.plane->physicsBody)).x);
        }, 1e9f);
        std::printf("%2.0f m/s: on the aim %.1f s after a drag stops (%d of %d rests), then within %.1f deg; elevator pumps %d, aileron reversals %d, G swings %d; nose off %.1f deg on average; lost %.0f m; stalled %.1f s\n",
                    speed, reacquired ? reacqSum / reacquired : 0.0f, reacquired, rests, glm::degrees(wander),
                    pitchSw.count, rollSw.count, gSw.count, glm::degrees(lagSum / n), alt0 - minAlt, stalledSteps / 60.0f);
        totalPitchPumps += pitchSw.count;
        totalRollPumps += rollSw.count;
        totalG += gSw.count;
        worstLag = std::max(worstLag, lagSum / n);
    }
    std::printf("drag: %d elevator pumps, %d aileron reversals, %d G swings in all; worst average lag %.1f deg\n",
                totalPitchPumps, totalRollPumps, totalG, glm::degrees(worstLag));
}

// Keyboard flying (assisted): hands off, a roll into a bank and let go, a pull and let go, a push,
// a roll back to level. Let go, it should hold what it was left with (bank, climb), never stall or
// over-G, and level the wings once they are nearly level.
void keys() {
    std::puts("== keys: keyboard flying; let go, it holds the bank and the climb ==");
    for (float speed : {45.0f, 70.0f}) {
        Sim s({0, 1500, 0}, speed, 0.85f);
        s.keyboard = true;
        float maxG = 0.0f, minG = 0.0f;
        int stalled = 0;
        auto watch = [&](Sim& x) {
            const auto& tm = x.airplane->telemetry();
            maxG = std::max(maxG, tm.gLoad);
            minG = std::min(minG, tm.gLoad);
            stalled += tm.stalled;
        };
        auto gamma = [&] { const auto& tm = s.airplane->telemetry(); return glm::degrees(std::asin(glm::clamp(tm.verticalSpeed / tm.airspeed, -1.0f, 1.0f))); };
        auto bank = [&] { return glm::degrees(s.airplane->telemetry().bank); };
        s.run(4.0f, watch, 1e9f);
        std::printf("%2.0f m/s hands off 4 s: climb %+.1f deg, bank %+.1f\n", speed, gamma(), bank());
        s.keyRoll = 1.0f;
        s.run(0.6f, watch, 1e9f);
        s.keyRoll = 0.0f;
        s.run(0.5f, watch, 1e9f);
        const float b0 = bank(), alt0 = s.plane->position.y;
        s.run(5.0f, watch, 1e9f);
        std::printf("   rolled right 0.6 s, let go: bank %+.1f -> %+.1f after 5 s, height %+.1f m\n", b0, bank(), s.plane->position.y - alt0);
        s.keyRoll = -1.0f;
        s.run(5.0f, [&](Sim& x) { watch(x); if (x.airplane->telemetry().bank < glm::radians(4.0f)) x.keyRoll = 0.0f; }, 1e9f);
        s.keyRoll = 0.0f;
        s.run(3.0f, watch, 1e9f);
        std::printf("   rolled back near level, let go: bank %+.1f after 3 s\n", bank());
        s.keyPitch = 1.0f;
        s.run(1.2f, watch, 1e9f);
        s.keyPitch = 0.0f;
        s.run(0.6f, watch, 1e9f);
        const float g0 = gamma();
        s.run(4.0f, watch, 1e9f);
        std::printf("   pulled 1.2 s, let go: climb %+.1f -> %+.1f deg after 4 s\n", g0, gamma());
        s.keyPitch = -1.0f;
        s.run(1.5f, watch, 1e9f);
        s.keyPitch = 0.0f;
        s.run(0.6f, watch, 1e9f);
        const float g1 = gamma();
        s.run(4.0f, watch, 1e9f);
        std::printf("   pushed 1.5 s, let go: climb %+.1f -> %+.1f deg after 4 s\n", g1, gamma());
        s.keyPitch = 1.0f;
        s.run(6.0f, [&](Sim& x) {
            watch(x);
            const auto& tm = x.airplane->telemetry();
            if (std::getenv("KEYS_TRACE") && int(std::round(x.t * 60.0f)) % 9 == 0)
                std::printf("     t=%5.2f spd=%4.1f aoa=%5.1f g=%5.2f pitch=%6.1f bank=%6.1f stick p=%5.2f r=%5.2f%s\n", x.t, tm.airspeed, glm::degrees(tm.angleOfAttack), tm.gLoad,
                            glm::degrees(tm.pitch), glm::degrees(tm.bank), x.airplane->controls.pitch, x.airplane->controls.roll, tm.stalled ? " STALL" : "");
        }, 1e9f);
        s.keyPitch = 0.0f;
        std::printf("   held the pull 6 s: G %.2f .. %.2f over the run, stalled %.1f s, speed %.0f m/s\n", minG, maxG, stalled / 60.0f,
                    s.airplane->telemetry().airspeed);
    }
}

// Settling: still aims a few degrees off the nose, all around it, from level flight. It should get
// there and stop, not rock its wings left and right around the aim.
void settleOne() {
    // SETTLE1="speed offDeg dirDeg" (default 60 15 45)
    float sp = 60.0f, offDeg = 15.0f, dirDeg = 45.0f;
    if (const char* e = std::getenv("SETTLE1")) std::sscanf(e, "%f %f %f", &sp, &offDeg, &dirDeg);
    Sim s({0, 1500, 0}, sp, sp > 70.0f ? 1.0f : 0.8f);
    const float a = glm::radians(dirDeg), o = glm::radians(offDeg);
    s.aim = glm::normalize(glm::vec3(std::sin(o) * std::sin(a), std::sin(o) * std::cos(a), -std::cos(o)));
    s.run(12.0f, nullptr, 0.25f);
}
// Leftover offset: still aims held 20 s (throttle, speed and aim elevation varied); the nose's
// average error over the last 5 s, as above/right of the nose in degrees.
void offset() {
    std::puts("== offset: still aims held 20 s; nose error over the last 5 s (above/right, deg) ==");
    float worst = 0.0f;
    for (float thr : {0.5f, 1.0f})
    for (float speed : {45.0f, 70.0f, 100.0f})
    for (float elev : {-20.0f, 0.0f, 10.0f, 25.0f})
    for (float side : {-60.0f, 0.0f, 15.0f, 90.0f}) {
        Sim s({0, 2500, 0}, speed, thr);
        const float e = glm::radians(elev), y = glm::radians(side);
        const glm::vec3 aimDir = glm::normalize(glm::vec3(std::sin(y) * std::cos(e), std::sin(e), -std::cos(y) * std::cos(e)));
        s.aim = aimDir;
        glm::vec2 sum(0.0f);
        float maxOff = 0.0f;
        int n = 0;
        for (int i = 0; i < 20 * 60; ++i) {
            s.run(1.0f / 60.0f, nullptr, 1e9f);
            if (i >= 15 * 60) {
                const glm::vec3 d = glm::inverse(s.plane->rotation) * aimDir;
                sum += glm::vec2(std::atan2(d.y, -d.z), std::atan2(d.x, -d.z));
                maxOff = std::max(maxOff, std::acos(glm::clamp(-d.z, -1.0f, 1.0f)));
                ++n;
            }
        }
        sum /= float(n);
        worst = std::max(worst, maxOff);
        const auto& tm = s.airplane->telemetry();
        std::printf("thr %.1f %3.0f m/s elev %+3.0f side %+3.0f: off %5.2f/%5.2f (max %5.2f) now %3.0f m/s bank %+5.1f slip %+5.2f stick p=%+5.2f r=%+5.2f y=%+5.2f%s\n",
                    thr, speed, elev, side, glm::degrees(sum.x), glm::degrees(sum.y), glm::degrees(maxOff), tm.airspeed, glm::degrees(tm.bank),
                    glm::degrees(std::asin(glm::clamp(-(glm::inverse(s.plane->rotation) * -tm.velocity).x / std::max(tm.airspeed, 1.0f), -1.0f, 1.0f))),
                    s.airplane->controls.pitch, s.airplane->controls.roll, s.airplane->controls.yaw, glm::degrees(maxOff) > 0.5f ? "  <--" : "");
    }
    std::printf("offset: worst %.2f deg\n", glm::degrees(worst));
}
// Reversal: the aim is dragged left into a turn, held, then dragged across to the right. The
// airplane should roll back through level into the right turn (the short way), not roll over
// through inverted, and not lose much height. REVERSE_TRACE=1 prints every 0.1 s.
void reverse() {
    std::puts("== reverse: turn left, then the aim dragged to the right ==");
    const bool trace = std::getenv("REVERSE_TRACE") != nullptr;
    int bad = 0, sank = 0;
    for (float speed : {50.0f, 80.0f})
    for (float leftDeg : {30.0f, 60.0f, 120.0f})
    for (float rightDeg : {30.0f, 90.0f})
    for (float rate : {60.0f, 150.0f}) {
        Sim s({0, 2500, 0}, speed, 0.9f);
        float yaw = 0.0f, target = -glm::radians(leftDeg);
        const float r = glm::radians(rate) / 60.0f;
        s.aim = glm::vec3(0, 0, -1);
        bool reversed = false;
        float revT = 0.0f, alt0 = 0.0f, minAlt = 1e9f, worstBank = 0.0f, minPitch = 0.0f;
        int phase = 0; // 0 dragging left, 1 holding, 2 dragging right, 3 holding
        float phaseT = 0.0f;
        s.run(14.0f, [&](Sim& x) {
            phaseT += 1.0f / 60.0f;
            if (phase == 0) { yaw = std::max(yaw - r, target); if (yaw == target) phase = 1, phaseT = 0.0f; }
            else if (phase == 1 && phaseT > 2.5f) { phase = 2; target = yaw + glm::radians(leftDeg + rightDeg); revT = x.t; alt0 = x.plane->position.y; reversed = true; }
            else if (phase == 2) { yaw = std::min(yaw + r, target); if (yaw == target) phase = 3; }
            // (heading: + yaw to the right; the aim on the horizon)
            x.aim = glm::vec3(std::sin(yaw), 0.0f, -std::cos(yaw));
            const auto& tm = x.airplane->telemetry();
            if (reversed && x.t < revT + 6.0f) {
                minAlt = std::min(minAlt, x.plane->position.y);
                worstBank = std::max(worstBank, std::abs(tm.bank));
                minPitch = std::min(minPitch, tm.pitch);
            }
            if (trace && reversed && x.t < revT + 6.0f && int(std::round(x.t * 60.0f)) % 6 == 0) {
                const glm::vec3 nose = x.plane->rotation * glm::vec3(0, 0, -1);
                std::printf("  t=%5.2f off=%5.1f bank=%6.1f pitch=%5.1f alt=%6.1f spd=%4.1f g=%4.2f stick p=%5.2f r=%5.2f  rollErr=%6.1f pErr=%6.1f yErr=%6.1f push=%d hold=%d\n",
                            x.t - revT, glm::degrees(std::acos(glm::clamp(glm::dot(nose, *x.aim), -1.0f, 1.0f))), glm::degrees(tm.bank), glm::degrees(tm.pitch),
                            x.plane->position.y - alt0, tm.airspeed, tm.gLoad, x.airplane->controls.pitch, x.airplane->controls.roll,
                            glm::degrees(x.pilot.lastRollError), glm::degrees(x.pilot.lastPitchError), glm::degrees(x.pilot.lastYawError), x.pilot.lastPushing, x.pilot.holdingBank());
            }
        }, 1e9f);
        const bool rolledOver = glm::degrees(worstBank) > 100.0f;
        bad += rolledOver;
        sank += alt0 - minAlt > 60.0f;
        std::printf("%2.0f m/s left %3.0f then right %2.0f at %3.0f deg/s: bank up to %5.1f, nose down to %5.1f, lost %5.1f m%s\n", speed, leftDeg, rightDeg, rate,
                    glm::degrees(worstBank), glm::degrees(minPitch), alt0 - minAlt, rolledOver ? "  <-- rolled over" : alt0 - minAlt > 60.0f ? "  (sank > 60 m)" : "");
    }
    std::printf("reverse: %d of 24 roll over through inverted, %d sink more than 60 m\n", bad, sank);
}

// OFFSET1="throttle speed elevDeg sideDeg seconds": one still aim, logged every 0.5 s.
void offsetOne() {
    float thr = 0.85f, sp = 50.0f, elev = 25.0f, side = 110.0f, secs = 20.0f;
    if (const char* e = std::getenv("OFFSET1")) std::sscanf(e, "%f %f %f %f %f", &thr, &sp, &elev, &side, &secs);
    Sim s({0, 2500, 0}, sp, thr);
    const float e = glm::radians(elev), y = glm::radians(side);
    s.aim = glm::normalize(glm::vec3(std::sin(y) * std::cos(e), std::sin(e), -std::cos(y) * std::cos(e)));
    s.run(secs, nullptr, 0.5f);
}

// One 5 deg step per direction at 60 m/s: how the nose closes in (angle off the aim over time).
void step5r() {
    Sim s({0, 1500, 0}, 60.0f, 0.8f);
    const float o = glm::radians(5.0f);
    const glm::vec3 aimDir = glm::normalize(glm::vec3(std::sin(o), 0.0f, -std::cos(o)));
    s.aim = aimDir;
    for (int i = 0; i < 5 * 60; ++i) {
        s.run(1.0f / 60.0f, nullptr, 1e9f);
        if ((i + 1) % 15 == 0) {
            const glm::vec3 d = glm::inverse(s.plane->rotation) * aimDir;
            const auto& tm = s.airplane->telemetry();
            const auto& c = s.airplane->controls;
            std::printf("t=%4.2f above=%5.2f right=%5.2f bank=%6.1f slip=%5.2f hdg=%5.2f  stick p=%5.2f r=%5.2f y=%5.2f\n", s.t,
                        glm::degrees(std::atan2(d.y, -d.z)), glm::degrees(std::atan2(d.x, -d.z)), glm::degrees(tm.bank),
                        glm::degrees(std::asin(glm::clamp(-(glm::inverse(s.plane->rotation) * -tm.velocity).x / tm.airspeed, -1.0f, 1.0f))),
                        glm::degrees(tm.heading), c.pitch, c.roll, c.yaw);
        }
    }
}
void step5() {
    for (int dirIdx = 0; dirIdx < 8; dirIdx += 2) {
        Sim s({0, 1500, 0}, 60.0f, 0.8f);
        const float a = glm::radians(45.0f * dirIdx), o = glm::radians(5.0f);
        const glm::vec3 aimDir = glm::normalize(glm::vec3(std::sin(o) * std::sin(a), std::sin(o) * std::cos(a), -std::cos(o)));
        s.aim = aimDir;
        std::printf("dir %3d:", 45 * dirIdx);
        for (int i = 0; i < 6 * 60; ++i) {
            s.run(1.0f / 60.0f, nullptr, 1e9f);
            if ((i + 1) % 30 == 0) {
                const glm::vec3 d = glm::inverse(s.plane->rotation) * aimDir;
                std::printf(" %4.1f/%4.1f", glm::degrees(std::atan2(d.y, -d.z)), glm::degrees(std::atan2(d.x, -d.z)));
            }
        }
        std::puts("   (aim above / right of the nose, deg, every 0.5 s)");
    }
}

void settle() {
    std::puts("== settle: still aims 3..25 deg off the nose in 8 directions, at 40, 60 and 90 m/s; last 4 s of 12 ==");
    int bad = 0;
    float timeSum[2] = {0, 0}, timeCount[2] = {0, 0}, worst = 0.0f;
    for (float speed : {40.0f, 60.0f, 90.0f})
    for (float offDeg : {3.0f, 8.0f, 15.0f, 25.0f}) {
        for (int dirIdx = 0; dirIdx < 8; ++dirIdx) {
            Sim s({0, 1500, 0}, speed, speed > 70.0f ? 1.0f : 0.8f);
            const float a = glm::radians(45.0f * dirIdx), o = glm::radians(offDeg); // 0 = up, 90 = right
            glm::vec3 aimDir = glm::normalize(glm::vec3(std::sin(o) * std::sin(a), std::sin(o) * std::cos(a), -std::cos(o)));
            s.aim = aimDir;
            float rollRms = 0.0f, maxErr = 0.0f, tIn = -1.0f;
            int n = 0;
            for (int i = 0; i < 12 * 60; ++i) {
                s.run(1.0f / 60.0f, nullptr, 1e9f);
                {   // time until the nose is within 0.5 deg of the aim and stays there
                    const glm::vec3 nose = s.plane->rotation * glm::vec3(0, 0, -1);
                    const bool in = glm::degrees(std::acos(glm::clamp(glm::dot(nose, aimDir), -1.0f, 1.0f))) < 0.5f;
                    if (!in) tIn = -1.0f;
                    else if (tIn < 0.0f) tIn = float(i + 1) / 60.0f;
                }
                if (i >= 8 * 60) {
                    const float p = (glm::inverse(s.plane->rotation) * s.scene.physics().angularVelocity(s.plane->physicsBody)).z;
                    rollRms += p * p; ++n;
                    const glm::vec3 nose = s.plane->rotation * glm::vec3(0, 0, -1);
                    maxErr = std::max(maxErr, std::acos(glm::clamp(glm::dot(nose, aimDir), -1.0f, 1.0f)));
                }
            }
            rollRms = std::sqrt(rollRms / n);
            timeSum[offDeg > 10.0f ? 1 : 0] += tIn < 0.0f ? 12.0f : tIn;
            timeCount[offDeg > 10.0f ? 1 : 0] += 1;
            worst = std::max(worst, tIn < 0.0f ? 12.0f : tIn);
            const bool ok = glm::degrees(rollRms) < 3.0f && glm::degrees(maxErr) < 2.0f;
            bad += !ok;
            if (std::getenv("SETTLE_ALL")) std::printf("  %2.0f m/s off %4.0f dir %3d: within 0.5 deg after %.1f s\n", speed, offDeg, 45 * dirIdx, tIn < 0.0f ? 12.0f : tIn);
            if (!ok) std::printf("%2.0f m/s off %4.0f dir %3d: roll rate rms %5.1f deg/s, nose off aim up to %5.1f deg %s\n",
                        speed, offDeg, 45 * dirIdx, glm::degrees(rollRms), glm::degrees(maxErr), "  <-- rocking / not there");
        }
    }
    std::printf("settle: %d of 96 cases rock or miss; nose within 0.5 deg after %.1f s on average (aims 3-8 deg off), %.1f s (15-25 deg off), worst %.1f s\n",
                bad, timeSum[0] / timeCount[0], timeSum[1] / timeCount[1], worst);
}

// Rolling into a turn should not climb: aims 45..135 deg to the side on the horizon, from level
// flight. While it rolls (until the bank is within 15 deg of the most it uses) the nose should not
// rise, and the altitude should hold.
void rollClimb() {
    std::puts("== roll climb: aim to the side on the horizon; nose rise and climb while rolling in ==");
    float worstRise = 0.0f, worstClimb = 0.0f;
    for (float speed : {50.0f, 80.0f})
    for (float side : {45.0f, 90.0f, 135.0f, -90.0f}) {
        Sim s({0, 1500, 0}, speed, 0.8f);
        const float y = glm::radians(side);
        s.aim = glm::vec3(std::sin(y), 0.0f, -std::cos(y));
        float maxPitch = 0.0f, maxAlt = s.plane->position.y, maxStick = 0.0f, maxBank = 0.0f;
        const float alt0 = s.plane->position.y;
        // first find the bank it settles into
        std::vector<float> banks, pitches, alts, sticks;
        const bool dbg = std::getenv("RC_DBG") && speed == 80.0f && side == 90.0f;
        for (int i = 0; i < 4 * 60; ++i) {
            s.run(1.0f / 60.0f, nullptr, 1e9f);
            const auto& tm = s.airplane->telemetry();
            if (dbg && i % 6 == 5) {
                const auto& c = s.airplane->controls;
                std::printf("  t=%.1f bank=%5.1f pitch=%5.1f aoa=%5.1f alt=%6.1f stick p=%5.2f r=%5.2f y=%5.2f rollErr=%5.1f load=%4.2f pErr=%5.1f trim=%5.2f slip=%5.1f\n", s.t,
                    glm::degrees(tm.bank), glm::degrees(tm.pitch), glm::degrees(tm.angleOfAttack), tm.altitude, c.pitch, c.roll, c.yaw,
                    glm::degrees(s.pilot.lastRollError), s.pilot.lastLoad, glm::degrees(s.pilot.lastPitchError), s.pilot.lastPitchTrim,
                    glm::degrees(tm.sideslip));
            }
            banks.push_back(std::abs(tm.bank)); pitches.push_back(tm.pitch); alts.push_back(tm.altitude);
            sticks.push_back(s.airplane->controls.pitch);
            maxBank = std::max(maxBank, std::abs(tm.bank));
        }
        for (size_t i = 0; i < banks.size() && banks[i] < maxBank - glm::radians(15.0f); ++i) {
            maxPitch = std::max(maxPitch, pitches[i]);
            maxAlt = std::max(maxAlt, alts[i]);
            maxStick = std::max(maxStick, sticks[i]);
        }
        std::printf("%2.0f m/s aim %4.0f deg: rolling in, nose rose %4.1f deg, climbed %4.1f m, stick up to %4.2f (bank peaks at %3.0f)\n",
                    speed, side, glm::degrees(maxPitch), maxAlt - alt0, maxStick, glm::degrees(maxBank));
        worstRise = std::max(worstRise, glm::degrees(maxPitch));
        worstClimb = std::max(worstClimb, maxAlt - alt0);
    }
    std::printf("rollclimb: worst nose rise %.1f deg, worst climb %.1f m while rolling in\n", worstRise, worstClimb);
}

// Roll feel: how hard the pilot pulls when the player rolls. (a) Keys: roll right by hand for a
// moment from level flight with the aim ahead, let go. (b) Mouse: the aim jumps to the side.
// Reports the peak G, stick and pitch rate, which is what feels violent.
void rollFeel() {
    std::puts("== rollfeel: peak G / stick / pitch rate when rolling by key or moving the aim sideways ==");
    float worstG = 0.0f;
    struct Peak {
        float g = 0, stick = 0, q = 0, bank = 0, rise = 0, alt0 = 0;
        void operator()(Sim& x) {
            const auto& tm = x.airplane->telemetry();
            g = std::max(g, tm.gLoad);
            stick = std::max(stick, x.airplane->controls.pitch);
            q = std::max(q, (glm::inverse(x.plane->rotation) * x.scene.physics().angularVelocity(x.plane->physicsBody)).x);
            bank = std::max(bank, std::abs(tm.bank));
            rise = std::max(rise, x.plane->position.y - alt0);
        }
    };
    for (float speed : {50.0f, 80.0f}) {
        for (float hold : {0.3f, 0.6f, 1.0f}) {
            Sim s({0, 1500, 0}, speed, 0.8f);
            s.aim = s.plane->rotation * glm::vec3(0, 0, -1);
            s.run(1.0f, nullptr, 1e9f);
            Peak p;
            p.alt0 = s.plane->position.y;
            auto m = [&](Sim& x) { p(x); };
            s.keyRoll = 1.0f;
            s.run(hold, m, 1e9f);
            s.keyRoll = 0.0f;
            s.run(4.0f, m, 1e9f);
            std::printf("%2.0f m/s key roll %.1f s (bank %3.0f): peak G %.2f, stick %.2f, pitch rate %4.1f deg/s, climbed %4.1f m\n",
                        speed, hold, glm::degrees(p.bank), p.g, p.stick, glm::degrees(p.q), p.rise);
            worstG = std::max(worstG, p.g);
        }
        for (float side : {20.0f, 45.0f, 90.0f}) {
            Sim s({0, 1500, 0}, speed, 0.8f);
            s.aim = s.plane->rotation * glm::vec3(0, 0, -1);
            s.run(1.0f, nullptr, 1e9f);
            const float y = glm::radians(side);
            s.aim = glm::vec3(std::sin(y), 0.0f, -std::cos(y));
            Peak p;
            p.alt0 = s.plane->position.y;
            s.run(4.0f, [&](Sim& x) { p(x); }, 1e9f);
            std::printf("%2.0f m/s aim %2.0f deg aside (bank %3.0f): peak G %.2f, stick %.2f, pitch rate %4.1f deg/s, climbed %4.1f m\n",
                        speed, side, glm::degrees(p.bank), p.g, p.stick, glm::degrees(p.q), p.rise);
            worstG = std::max(worstG, p.g);
        }
    }
    std::printf("rollfeel: worst G %.2f\n", worstG);
}

// Barrel roll: mouse aim on, hold pull and roll together for a full turn of bank, let go.
void barrel() {
    std::puts("== barrel roll: mouse aim on, half pull + full right roll until 360 deg of roll, let go ==");
    Sim s({0, 800, 0}, 70.0f, 1.0f);
    s.aim = s.plane->rotation * glm::vec3(0, 0, -1);
    s.run(1.0f, nullptr, 1.0f);
    s.keyPitch = 0.5f;
    s.keyRoll = 1.0f;
    float rolled = 0.0f;
    s.run(12.0f, [&](Sim& x) {
        if (rolled > 6.2831853f) { x.keyPitch = x.keyRoll = 0.0f; return; }
        rolled += -(glm::inverse(x.plane->rotation) * x.scene.physics().angularVelocity(x.plane->physicsBody)).z / 60.0f;
    }, 0.5f);
    std::printf("rolled %.0f deg\n", glm::degrees(rolled));
    s.run(10.0f, nullptr, 1.0f);
}

void aim() {
    std::puts("== mouse aim: 90 deg right and 15 deg up, then 30 deg down, then straight back ==");
    Sim s({0, 600, 0}, 50.0f, 0.8f);
    auto dir = [](float yawDeg, float pitchDeg) {
        const float y = glm::radians(yawDeg), p = glm::radians(pitchDeg);
        return glm::vec3(std::sin(y) * std::cos(p), std::sin(p), -std::cos(y) * std::cos(p));
    };
    s.aim = dir(90, 15);
    s.run(12.0f, nullptr, 1.0f);
    s.aim = dir(90, -30);
    s.run(8.0f, nullptr, 1.0f);
    s.aim = dir(0, 0);
    s.run(15.0f, nullptr, 1.0f);
}

void turn() {
    std::puts("== level turn: mouse aim 90 deg right on the horizon, then 120 deg left ==");
    Sim s({0, 600, 0}, 50.0f, 0.8f);
    auto dir = [](float yawDeg) { const float y = glm::radians(yawDeg); return glm::vec3(std::sin(y), 0.0f, -std::cos(y)); };
    s.aim = dir(90);
    s.run(10.0f, nullptr, 0.5f);
    s.aim = dir(-30);
    s.run(12.0f, nullptr, 0.5f);
}

void climb() {
    std::puts("== climb: full throttle, aim 10 deg up, from 100 m ==");
    Sim s({0, 100, 0}, 45.0f, 1.0f);
    s.aim = glm::normalize(glm::vec3(0, std::sin(0.17f), -1));
    s.run(300.0f, nullptr, 20.0f);
}

void damage() {
    std::puts("== damage: blast the left outer wing off in level flight ==");
    Sim s({0, 600, 0}, 50.0f, 0.7f);
    s.run(2.0f, nullptr, 1.0f);
    const glm::vec3 tip = s.plane->position + s.plane->rotation * glm::vec3(-4.0f, -0.7f, -0.5f);
    std::printf("removed %d voxels\n", s.scene.explode(tip, 1.5f, 1.0f));
    s.run(10.0f, nullptr, 1.0f);
}

// --- Guns ----------------------------------------------------------------------------------------

// One gun hit (as Combat makes them) into level flight on mouse aim: does the airplane fly on?
void hitTest(glm::vec3 voxel, const char* where) {
    std::printf("== hit: one 12.7 mm hit in the %s at voxel (%.1f, %.1f, %.1f), level flight on mouse aim ==\n", where, voxel.x, voxel.y, voxel.z);
    Sim s({0, 1200, 0}, 60.0f, 0.8f);
    s.aim = glm::vec3(0, 0, -1);
    s.run(6.0f, nullptr, 2.0f);
    const size_t before = s.plane->solidCount();
    const glm::vec3 c = glm::vec3(s.plane->localToWorld() * glm::vec4(voxel, 1.0f));
    std::printf("removed %d voxels (of %zu); mass %.0f kg, CoM (body) before ", s.plane->carveSphere(c, 0.25f, 1.0f), before,
                s.scene.physics().mass(s.plane->physicsBody));
    const glm::vec3 com0 = glm::inverse(s.plane->rotation) * (s.scene.physics().centerOfMass(s.plane->physicsBody) - s.plane->position);
    std::printf("(%.3f %.3f %.3f)\n", com0.x, com0.y, com0.z);
    s.run(0.1f, nullptr, 1.0f);
    const glm::vec3 com1 = glm::inverse(s.plane->rotation) * (s.scene.physics().centerOfMass(s.plane->physicsBody) - s.plane->position);
    std::printf("after: mass %.0f kg, CoM (%.3f %.3f %.3f)\n", s.scene.physics().mass(s.plane->physicsBody), com1.x, com1.y, com1.z);
    s.run(14.0f, nullptr, 2.0f);
}

// Exterior ballistics of the 12.7 mm round: time, speed and drop by range, fired level.
void ballisticsTable() {
    for (float alt : {0.0f, 3000.0f}) {
        std::printf("== ballistics: 12.7 mm ball fired level at %.0f m, gun at rest ==\n", alt);
        const BulletSpec b;
        glm::vec3 p(0.0f, alt, 0.0f), v(b.muzzleVelocity, 0.0f, 0.0f);
        float t = 0.0f, next = 100.0f;
        const float e0 = b.muzzleVelocity * b.muzzleVelocity;
        while (next <= 1500.0f && t < 6.0f) {
            const glm::vec3 pp = p, vp = v;
            ballistics::step(b, p, v, 1.0f / 60.0f);
            t += 1.0f / 60.0f;
            if (p.x >= next) {
                const float f = (next - pp.x) / (p.x - pp.x);
                const float speed = glm::length(glm::mix(vp, v, f));
                std::printf("  %5.0f m: %.3f s, %4.0f m/s (Mach %.2f), drop %5.2f m, energy %3.0f%%\n", next, t - (1.0f - f) / 60.0f,
                            speed, speed / ballistics::speedOfSound(alt), alt - glm::mix(pp.y, p.y, f), 100.0f * speed * speed / e0);
                next += 100.0f;
            }
        }
    }
}

// The lead computing sight: one round fired along the solution, flown against the target's real
// path (straight, or a steady turn). How close does it pass?
void leadTest() {
    std::puts("== lead: one round along the sight's solution vs the target's true path (shooter level at 70 m/s) ==");
    const BulletSpec b;
    const glm::vec3 origin(0.0f, 1000.0f, 0.0f), shooterVel(0.0f, 0.0f, -70.0f);
    struct Case {
        const char* name;
        glm::vec3 pos, vel;
        glm::vec3 turnTowards; // direction of the turn's center (zero: straight)
        float g;
    };
    const Case cases[] = {
        {"crossing 400 m, 60 m/s, straight", {0, 1000, -400}, {60, 0, 0}, {0, 0, 0}, 0.0f},
        {"tail chase 300 m, 60 m/s, straight", {0, 1010, -300}, {0, 0, -60}, {0, 0, 0}, 0.0f},
        {"head on 800 m, 60 m/s", {0, 1000, -800}, {0, 0, 60}, {0, 0, 0}, 0.0f},
        {"crossing 300 m, 4 g turn away", {0, 1000, -300}, {60, 0, 0}, {0, 0, -1}, 4.0f},
        {"30 deg off 500 m, 3 g pull-up", {250, 1000, -433}, {50, 0, -30}, {0, 1, 0}, 3.0f},
        {"tail chase 250 m, 5 g level turn", {0, 1000, -250}, {0, 0, -65}, {1, 0, 0}, 5.0f},
    };
    const float dt = 1.0f / 60.0f;
    for (const Case& c : cases) {
        const float speed = glm::length(c.vel);
        std::function<glm::vec3(float)> path;
        glm::vec3 accel(0.0f);
        if (c.g > 0.0f) {
            const glm::vec3 n = glm::normalize(c.turnTowards - c.vel * glm::dot(c.turnTowards, c.vel) / (speed * speed));
            const float r = speed * speed / (c.g * 9.81f), w = speed / r;
            const glm::vec3 center = c.pos + n * r, uu = -n, ww = c.vel / speed;
            path = [=](float t) { return center + r * (uu * std::cos(w * t) + ww * std::sin(w * t)); };
            accel = n * (c.g * 9.81f);
        } else {
            path = [=](float t) { return c.pos + c.vel * t; };
        }
        for (bool useAccel : {false, true}) {
            if (useAccel && c.g == 0.0f) continue;
            ballistics::LeadInput in;
            in.origin = origin;
            in.shooterVelocity = shooterVel;
            in.targetPos = c.pos;
            in.targetVel = c.vel;
            in.targetAccel = useAccel ? accel : glm::vec3(0.0f);
            const auto sol = ballistics::solveLead(b, in);
            // Fly the round against the true path; closest approach (linear within each step).
            glm::vec3 p = origin, v = shooterVel + sol.direction * b.muzzleVelocity;
            glm::vec3 prevRel = p - path(0.0f);
            float best = 1e9f, t = 0.0f;
            for (int i = 0; i < 240; ++i) {
                ballistics::step(b, p, v, dt);
                t += dt;
                const glm::vec3 rel = p - path(t), d = rel - prevRel;
                const float s = glm::dot(d, d) > 0.0f ? std::clamp(-glm::dot(prevRel, d) / glm::dot(d, d), 0.0f, 1.0f) : 0.0f;
                best = std::min(best, glm::length(prevRel + d * s));
                prevRel = rel;
            }
            const float leadDeg = glm::degrees(std::acos(std::clamp(glm::dot(sol.direction, glm::normalize(c.pos - origin)), -1.0f, 1.0f)));
            std::printf("  %-36s %s: %s, tof %.2f s, lead %4.1f deg, round passes %.2f m from it\n", c.name,
                        useAccel ? "with accel" : "velocity  ", sol.valid ? "solved" : "NO SOLUTION", sol.timeOfFlight, leadDeg, best);
        }
    }
}

// A player gunner (the gunsight flown with mouse aim) against one bot, with the game's Combat.
struct CombatSim {
    Scene scene;
    ParticleSystem particles;
    Effects effects;
    Combat combat;
    VoxelObject* plane = nullptr;
    std::unique_ptr<Airplane> airplane;
    MouseAimPilot pilot;
    float t = 0.0f;
    double ms = 0.0;
    int steps = 0;
    bool playerCrashed = false;

    explicit CombatSim(float distance) {
        AirplaneModel m = buildTrainerAirplane();
        airplane = std::make_unique<Airplane>(m.spec);
        m.object.position = {0.0f, 1200.0f, 0.0f};
        plane = &scene.add(std::move(m.object), BodyType::Dynamic, glm::vec3(0, 0, -60.0f));
        airplane->attach(scene, *plane);
        airplane->controls.throttle = 1.0f;
        airplane->onCrash = [this](glm::vec3, float, float) { playerCrashed = true; combat.playerCrashed(); };
        combat.settings.bots = 1;
        combat.settings.botsRespawn = false;
        combat.settings.spawnDistance = distance;
        combat.settings.spawnHeight = 1000.0f;
        combat.settings.autoTarget = true; // (the game's player picks targets with MMB)
        combat.settings.logHits = std::getenv("LOG_HITS") != nullptr;
        Sim::tuneGains(pilot);
    }
    bool alive() const { return plane && const_cast<Scene&>(scene).contains(plane); }
    void step(float dt) {
        Combat::World w{scene, particles, effects, nullptr, nullptr};
        if (alive()) {
            const CombatHud h = combat.hud(1.0f);
            const glm::vec3 nose = plane->rotation * glm::vec3(0, 0, -1);
            glm::vec3 aim = nose;
            bool fire = false;
            if (h.target && !h.target->downed) {
                aim = h.target->lead ? *h.target->lead : glm::normalize(h.target->position - plane->position);
                // Nose within ~3 m of the solution at the target's range (a fixed angle is far too tight up close).
                const float tol = std::max(std::atan(3.0f / std::max(h.target->range, 1.0f)), glm::radians(0.4f));
                fire = h.target->lead && h.target->range < h.effectiveRange && glm::dot(nose, *h.target->lead) > std::cos(tol);
            }
            if (plane->position.y < 300.0f) aim.y = std::max(aim.y, 0.2f), aim = glm::normalize(aim);
            { static const float gain = std::getenv("OVERAIM") ? float(std::atof(std::getenv("OVERAIM"))) : 1.0f; aim = overAim(nose, aim, gain); }
            auto& ph = scene.physics();
            MouseAimPilot::State st;
            st.rotation = plane->rotation;
            st.angularVelocity = glm::inverse(plane->rotation) * ph.angularVelocity(plane->physicsBody);
            st.velocity = ph.linearVelocity(plane->physicsBody);
            const AirplaneControls c = pilot.fly(st, aim, dt);
            airplane->controls.pitch = c.pitch;
            airplane->controls.roll = c.roll;
            airplane->controls.yaw = c.yaw;
            combat.playerTrigger = fire;
            airplane->fixedUpdate(scene, *plane, dt, [](float, float) { return 0.0f; });
        }
        const auto t0 = std::chrono::steady_clock::now();
        combat.beforePhysics(w, alive() ? plane : nullptr, airplane.get(), dt);
        scene.fixedUpdate(dt);
        combat.afterPhysics(w, dt);
        ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++steps;
        particles.update(dt);
        t += dt;
    }
    void log() {
        const CombatHud h = combat.hud(1.0f);
        const auto& tm = airplane->telemetry();
        std::printf("t=%5.1f  ", t);
        if (h.target) {
            std::printf("target %s %5.0f m, health %3.0f%%%s  ", h.target->label.c_str(), h.target->range, h.target->health * 100.0f,
                        h.target->downed ? " DOWN" : "");
            if (h.target->lead && alive()) {
                const glm::vec3 nose = plane->rotation * glm::vec3(0, 0, -1);
                std::printf("nose off pipper %5.2f deg  ", glm::degrees(std::acos(std::clamp(glm::dot(nose, *h.target->lead), -1.0f, 1.0f))));
            } else {
                std::printf("no solution                ");
            }
        } else {
            std::printf("no target                                              ");
        }
        std::printf("| rounds %4d hits %3d | you: wing %3.0f%% engine %3.0f%% alt %5.0f %3.0f m/s, hits taken %d | %.2f ms/step\n",
                    combat.roundsFired(), combat.playerHits(), tm.wingHealth * 100.0f, tm.engineHealth * 100.0f,
                    alive() ? plane->position.y : 0.0f, tm.airspeed, combat.hitsTaken(), steps ? ms / steps : 0.0);
        for (const auto& b : combat.botStatus()) {
            // (Its mass too: a shape rebuild after a hit once left it at the voxels' 18 t.)
            float mass = 0.0f;
            for (const auto& o : scene.objects())
                if (o->name == "bot " + b.name.substr(4) && o->physicsBody != kInvalidBody) mass = scene.physics().mass(o->physicsBody);
            std::printf("         %s: %-8s%s target %s, alt %5.0f, %3.0f m/s, health %3.0f%%, %.0f kg\n", b.name.c_str(), b.mode,
                        b.firing ? " FIRING" : "       ", b.target.empty() ? "-" : b.target.c_str(), b.position.y, b.speed,
                        b.health * 100.0f, mass);
        }
    }
};

// Multiplayer with guns, on loopback: a host with its airplane (firing; the host sets it alight) and a
// bot, a client 300 m behind it, and a second client who joins later.
//   - the client sees both host airplanes (the bot flagged), the host's trigger and the fire;
//   - the client fires a real round at its copy of the host's airplane; the hit (with the round's
//     story) passes the host's checks and lands on the host's real airplane at the same voxel;
//     a hole off the round's path, an oversized one, a round from nowhere near the shooter and a
//     request forged in the host's name are refused;
//   - the late joiner's copy of the host's airplane has exactly the damage the real one has, and burns.
int multiplayerTest() {
    std::puts("== mp: host, client and a late joiner on loopback; trigger, fire, checked gun hits, late damage ==");
    auto sceneA = std::make_unique<Scene>(), sceneB = std::make_unique<Scene>(), sceneC = std::make_unique<Scene>();
    auto mpA = std::make_unique<Multiplayer>(), mpB = std::make_unique<Multiplayer>(), mpC = std::make_unique<Multiplayer>();
    Scene &sa = *sceneA, &sb = *sceneB, &sc = *sceneC;
    Multiplayer &a = *mpA, &b = *mpB, &c = *mpC;
    // A bad network if asked: MP_LATENCY=ms (one way, every peer), MP_JITTER=ms.
    for (Multiplayer* m : {&a, &b, &c}) {
        if (const char* v = std::getenv("MP_LATENCY")) m->session().settings.simulatedLatency = float(std::atof(v)) / 1000.0f;
        if (const char* v = std::getenv("MP_JITTER")) m->session().settings.simulatedJitter = float(std::atof(v)) / 1000.0f;
    }
    if (!a.host(0)) { std::puts("FAIL: cannot open a UDP port"); return 1; }
    const std::string address = "127.0.0.1:" + std::to_string(a.session().port());
    b.join(address);
    auto addPlane = [](Scene& s, glm::vec3 at, const char* name) {
        AirplaneModel m = buildTrainerAirplane();
        m.object.name = name;
        m.object.position = at;
        return &s.add(std::move(m.object), BodyType::Dynamic, glm::vec3(0, 0, -60.0f));
    };
    VoxelObject* pa = addPlane(sa, {0, 1000, 0}, "host airplane");
    VoxelObject* botA = addPlane(sa, {100, 1000, 0}, "host bot");
    VoxelObject* pb = addPlane(sb, {0, 1000, 300}, "client airplane"); // 300 m behind the host, nose on it
    for (Scene* s : {&sa, &sb, &sc}) s->physics().setGroundPlane(false);
    auto carve = [](VoxelObject& t, glm::vec3 p, float r, float s) {
        t.carveSphere(glm::vec3(t.localToWorld() * glm::vec4(p, 1.0f)), r, s);
    };
    struct Got { const VoxelObject* target = nullptr; glm::vec3 point{0.0f}; int count = 0; } got;
    a.applyHit = [&](VoxelObject& t, glm::vec3 p, float r, float s, bool) { carve(t, p, r, s); got = {&t, p, got.count + 1}; };
    int confirmed = 0; // the client's own hit, confirmed: its hole comes now
    b.applyHit = [&](VoxelObject& t, glm::vec3 p, float r, float s, bool quiet) { carve(t, p, r, s); confirmed += quiet; };
    int lateQuiet = 0, lateLoud = 0;
    c.applyHit = [&](VoxelObject& t, glm::vec3 p, float r, float s, bool quiet) { carve(t, p, r, s); (quiet ? lateQuiet : lateLoud)++; };
    const float dt = 1.0f / 60.0f;
    const glm::vec3 fireAt(52.5f, 14.5f, 10.5f);
    const BulletSpec bullet;
    int fails = 0;
    auto fail = [&](const char* what) {
        std::printf("FAIL: %s\n", what);
        ++fails;
    };
    // The client's round in flight.
    struct Shot {
        bool flying = false;
        glm::vec3 p{0.0f}, v{0.0f};
        Multiplayer::Round round;
    } shot;
    glm::vec3 hitPoint(0.0f);
    int phase = 0; // 0 connecting, 1 round flying, 2 requests sent, 5-6 the jump cheat, 3 late joiner in, 4 done
    double phaseAt = 0.0;
    bool fireSet = false;
    const auto start = std::chrono::steady_clock::now();
    auto now = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    for (int frame = 0; now() < 20.0 && phase != 4 && !fails; ++frame) {
        // Real time, a physics step a frame (the network's clock and the airplanes' motion agree).
        std::this_thread::sleep_until(start + std::chrono::microseconds(int64_t(frame * 1e6 / 60.0)));
        const double t = now();
        const Multiplayer::LocalPlane la[] = {{pa, 1, false, true}, {botA, 7, true, false}};
        const Multiplayer::LocalPlane lb[] = {{pb, 1, false, true}}; // (its guns are firing)
        a.update(sa, la, t);
        b.update(sb, lb, t);
        if (phase >= 3) c.update(sc, {}, t);
        a.fixedUpdate(sa, dt);
        b.fixedUpdate(sb, dt);
        if (phase >= 3) c.fixedUpdate(sc, dt);
        for (Scene* s : {&sa, &sb, &sc}) s->fixedUpdate(dt);
        if (!fireSet && t > 1.0) { // the host sets its own airplane alight (as its Combat would)
            a.setFire(pa, true, fireAt);
            fireSet = true;
        }
        const VoxelObject* hostCopy = nullptr;
        for (const auto& r : b.remotePlanes())
            if (!r.bot) hostCopy = r.object;

        if (phase == 0 && t > 2.5) {
            int bots = 0, firing = 0;
            for (const auto& r : b.remotePlanes()) {
                bots += r.bot;
                firing += r.trigger;
            }
            glm::vec3 where(0.0f);
            const bool burns = hostCopy && b.fireOf(hostCopy, where) && glm::distance(where, fireAt) < 1e-3f;
            std::printf("client sees %zu remote airplanes: %d bot(s), %d firing; the host's burns (at the right place): %s\n",
                        b.remotePlanes().size(), bots, firing, burns ? "yes" : "no");
            if (b.remotePlanes().size() != 2 || bots != 1 || firing != 1 || !burns || !hostCopy) {
                fail("expected the host's airplane (firing, burning) and its bot");
                break;
            }
            // Fire one round from the client's airplane at its copy of the host's (a little high: drop).
            const glm::vec3 vel = sb.physics().linearVelocity(pb->physicsBody);
            const glm::vec3 dir = glm::normalize(hostCopy->position + glm::vec3(0, 0.6f, 0) - pb->position);
            shot = {true, pb->position, vel + dir * bullet.muzzleVelocity, {}};
            shot.round = {1, b.simTime(), shot.p, shot.v, 0.0, 0.0};
            phase = 1;
            phaseAt = t;
        } else if (phase == 1) {
            // Fly it against the copy, in the copy's frame over the step (as Combat does).
            const glm::vec3 p0 = shot.p;
            ballistics::step(bullet, shot.p, shot.v, dt);
            const glm::mat4 prev = VoxelObject::makeLocalToWorld(hostCopy->prevPosition, hostCopy->prevRotation, hostCopy->voxelSize(),
                                                                 hostCopy->dims());
            const glm::vec3 q0 = glm::vec3(hostCopy->localToWorld() * glm::inverse(prev) * glm::vec4(p0, 1.0f));
            const glm::vec3 seg = shot.p - q0;
            if (auto hit = hostCopy->raycast(q0, glm::normalize(seg), glm::length(seg))) {
                hitPoint = glm::vec3(hit->voxel) + 0.5f;
                shot.round.hitTime = b.simTime();
                std::printf("the client's round hit its copy at voxel (%.1f, %.1f, %.1f) after %.2f s\n", hitPoint.x, hitPoint.y,
                            hitPoint.z, shot.round.hitTime - shot.round.fireTime);
                if (!b.hit(hostCopy, pb, hitPoint, 0.25f, 1.2f, shot.round)) fail("the client couldn't send the hit");
                b.hit(hostCopy, pb, hitPoint, 5.0f, 1.2f, shot.round);                                // too big
                b.hit(hostCopy, pb, hitPoint + glm::vec3(-50.0f, 0.0f, 0.0f), 0.25f, 1.2f, shot.round); // 5 m off its path
                Multiplayer::Round faked = shot.round;
                faked.firePos += glm::vec3(0.0f, 0.0f, -250.0f); // from right behind the target, not from its guns
                b.hit(hostCopy, pb, hitPoint, 0.25f, 1.2f, faked);
                // Forged in the host's name (entity 1 is the host's first; the client doesn't own it).
                voxel::net::ByteWriter w;
                w.u32(1);
                w.u32(1);
                w.u32(9);
                w.f64(shot.round.fireTime);
                w.vec3(shot.round.firePos);
                w.vec3(shot.round.fireVel);
                w.f64(shot.round.hitTime);
                w.f64(shot.round.hitTime);
                w.vec3(hitPoint);
                w.f32(0.25f);
                w.f32(1.2f);
                b.session().send(voxel::net::kHostPeer, Multiplayer::kHitRequest, w.data);
                phase = 2;
                phaseAt = t;
            } else if (t > phaseAt + 2.0) {
                fail("the client's round missed its copy");
            }
        } else if (phase == 2 && ((got.count > 0 && a.hitsRejected() >= 4 && confirmed > 0) || t > phaseAt + 2.0)) {
            std::printf("host: %d hit(s) applied, %d refused (last: %s); the client made its hole when confirmed: %s\n", got.count,
                        a.hitsRejected(), a.lastRejection().c_str(), confirmed ? "yes" : "no");
            if (got.count != 1 || got.target != pa || glm::distance(got.point, hitPoint) > 1e-3f) fail("the good hit didn't land right");
            if (a.hitsRejected() != 4) fail("the bad hits weren't all refused");
            if (confirmed != 1) fail("the client's hole didn't come with the confirmation");
            // Cheat: the client's airplane jumps 300 m up (as a lying client would report it).
            sb.physics().setTransform(pb->physicsBody, pb->position + glm::vec3(0.0f, 300.0f, 0.0f), pb->rotation);
            phase = 5;
            phaseAt = t;
        } else if (phase == 5 && t > phaseAt + 1.0) {
            // Then it asks for a hit (a round that did pass, from before): its flight isn't believable.
            Multiplayer::Round again = shot.round;
            again.id = 2;
            b.hit(hostCopy, pb, hitPoint, 0.25f, 1.2f, again);
            phase = 6;
            phaseAt = t;
        } else if (phase == 6 && (a.hitsRejected() >= 5 || t > phaseAt + 2.0)) {
            std::printf("after its jump, the client's hit: %s (%s)\n", a.hitsRejected() >= 5 ? "refused" : "NOT refused",
                        a.lastRejection().c_str());
            if (a.hitsRejected() < 5 || a.lastRejection() != "its flight isn't believable") fail("a client that jumped could still hit");
            c.join(address);
            phase = 3;
            phaseAt = t;
        } else if (phase == 3) {
            const VoxelObject* copy = nullptr;
            for (const auto& r : c.remotePlanes())
                if (!r.bot && r.owner == voxel::net::kHostPeer) copy = r.object;
            glm::vec3 where(0.0f);
            if (copy && lateQuiet > 0 && copy->solidCount() == pa->solidCount() && c.fireOf(copy, where)) {
                std::printf("late joiner's copy of the host's airplane: %zu voxels, the real one %zu (%d old hit(s) made again), burning\n",
                            copy->solidCount(), pa->solidCount(), lateQuiet);
                if (lateLoud) fail("old hits weren't quiet");
                phase = 4;
            } else if (t > phaseAt + 5.0) {
                std::printf("late joiner's copy: %zu voxels, the real one %zu\n", copy ? copy->solidCount() : 0, pa->solidCount());
                fail("the late joiner doesn't see the damage or the fire");
            }
        }
    }
    if (phase != 4 && !fails) fail("timed out");
    c.leave(sc);
    b.leave(sb);
    a.leave(sa);
    mpC.reset();
    mpB.reset();
    mpA.reset();
    sceneC.reset();
    sceneB.reset(); // (no ground plane: this used to crash, see "teardown")
    sceneA.reset();
    std::puts(fails ? "mp: FAILED" : "mp: ok");
    return fails;
}


void gunnery(bool fightBack, float seconds) {
    std::printf("== %s: the sight-following gunner against one %s bot ==\n", fightBack ? "dogfight" : "gunnery",
                fightBack ? "fighting" : "target drone");
    CombatSim s(fightBack ? 1500.0f : 700.0f);
    s.combat.settings.botsPassive = !fightBack;
    s.combat.settings.botSkill = 0.6f;
    float nextLog = 0.0f, downAt = -1.0f;
    while (s.t < seconds) {
        s.step(1.0f / 60.0f);
        // (An aim exactly on the nose once made NaN controls: see overAim.)
        if (s.alive() && !std::isfinite(s.plane->position.x + s.plane->position.y + s.plane->position.z)) {
            std::printf("FAIL: the player's airplane went NaN at t=%.2f\n", s.t);
            break;
        }
        if (s.t >= nextLog) {
            s.log();
            nextLog += 5.0f;
        }
        if (downAt < 0.0f && s.combat.downedBots() > 0) {
            downAt = s.t;
            std::printf("-- bot down at t=%.1f s after %d hits of %d rounds --\n", s.t, s.combat.playerHits(), s.combat.roundsFired());
        }
        if (downAt >= 0.0f && s.t > downAt + 5.0f) break;
    }
    s.log();
    std::printf("result: kills %d, accuracy %.1f%%, player %s\n", s.combat.kills(),
                s.combat.roundsFired() ? 100.0f * float(s.combat.playerHits()) / float(s.combat.roundsFired()) : 0.0f,
                !s.alive() ? "gone" : s.playerCrashed ? "crashed" : "flying");
}

// The host's flight check (FlightCheck) on real flights and on cheats. A dogfight (the gunner against
// a fighting bot: hard turns, breaks, jinks, maybe a crash) is recorded as the network would send it
// (30 states a second); both airplanes must stay trusted. Then the bot's recorded flight, doctored
// from 20 s on, must not be: a speed hack, a teleport, a climb the engine can't give, a flat turn.
int flightCheckTest() {
    using voxel::net::NetTransform;
    using Track = std::vector<std::pair<double, NetTransform>>;
    std::puts("== flightcheck: the host's check of reported flights, honest and doctored ==");
    const FlightLimits limits = FlightLimits::forAirplane(buildTrainerAirplane().spec);
    std::printf("limits: %.0f W/kg, lift and drag %.4f m/s^2 per Pa (sideways %.4f), thrust %.1f m/s^2\n", limits.powerPerMass,
                limits.aeroPerQ, limits.sideAeroPerQ, limits.thrustAccel);
    CombatSim s(1500.0f);
    s.combat.settings.botSkill = 0.8f;
    Track player, bot;
    auto state = [&](const VoxelObject& o) {
        NetTransform t;
        t.position = o.position;
        t.rotation = o.rotation;
        t.velocity = s.scene.physics().pointVelocity(o.physicsBody, o.position);
        t.angularVelocity = s.scene.physics().angularVelocity(o.physicsBody);
        return t;
    };
    for (int step = 0; s.t < 120.0f; ++step) {
        s.step(1.0f / 60.0f);
        if (step % 2) continue; // 30 states a second
        if (s.alive()) player.push_back({s.t, state(*s.plane)});
        for (const auto& o : s.scene.objects())
            if (o->name == "bot 1") bot.push_back({s.t, state(*o)});
    }
    std::printf("recorded %zu player states, %zu bot states; kills %d, player %s\n", player.size(), bot.size(), s.combat.kills(),
                s.playerCrashed ? "crashed" : "flying");
    int fails = 0;
    // honest: never distrusted; oneOff: distrusted at some point; sustained: still distrusted at the end.
    enum Expect { honest, oneOff, sustained };
    auto run = [&](const char* name, const Track& track, Expect expect) {
        FlightCheck f;
        f.limits = limits;
        bool everDistrusted = false;
        double firstAt = -1.0, trustedTime = 0.0, cheatTime = 0.0;
        for (size_t i = 0; i < track.size(); ++i) {
            const auto& [t, st] = track[i];
            f.state(t, st);
            const double dt = i ? t - track[i - 1].first : 0.0;
            if (t >= 20.0) (f.trusted(t) ? trustedTime : cheatTime) += dt;
            if (!f.trusted(t)) {
                if (!everDistrusted) firstAt = t;
                everDistrusted = true;
            }
        }
        const bool atEnd = !f.trusted(track.back().first);
        const bool ok = expect == honest ? !everDistrusted : expect == oneOff ? everDistrusted : atEnd;
        std::printf("  %-34s %s: %3d impossible moves, %s", name, ok ? "ok  " : "FAIL", f.violations(),
                    everDistrusted ? "distrusted" : "trusted");
        if (everDistrusted)
            std::printf(" from t=%.1f, %.0f%% of the time after 20 s%s", firstAt, 100.0 * cheatTime / std::max(cheatTime + trustedTime, 1e-6),
                        atEnd ? ", still at the end" : "");
        std::printf("%s\n", f.violations() ? (" (last: " + f.lastViolation() + ")").c_str() : "");
        if (expect == honest)
            std::printf("     closest to the bounds: %.0f J/kg beyond in 1 s (slack %.0f); energy account at least %.0f (debt from -%.0f)\n",
                        f.worstEnergy(), limits.energySlack, f.lowestAccount(), limits.energyDebtSlack);
        fails += ok ? 0 : 1;
    };
    run("player, honest", player, honest);
    run("bot, honest", bot, honest);
    // On the ground: a takeoff (the wheels carry it, the roll, the rotation) and a climb; then a dive
    // into the ground (a crash: forgiven as one event, distrusted at most a little after it).
    {
        Sim g({0.0f, 1.62f, 0.0f}, 0.0f, 1.0f);
        g.scene.physics().setGroundPlane(true);
        Track takeoff, crash;
        auto stateOf = [&](Sim& x) {
            NetTransform st;
            st.position = x.plane->position;
            st.rotation = x.plane->rotation;
            st.velocity = x.scene.physics().pointVelocity(x.plane->physicsBody, x.plane->position);
            st.angularVelocity = x.scene.physics().angularVelocity(x.plane->physicsBody);
            return st;
        };
        int n = 0;
        auto climbOut = [&](Sim& x) {
            const auto& tm = x.airplane->telemetry();
            const float pitch = tm.wheelsOnGround > 0 && tm.airspeed < 30.0f ? 0.0f : glm::radians(12.0f);
            x.aim = glm::vec3(0.0f, std::sin(pitch), -std::cos(pitch));
            if (n++ % 2 == 0) takeoff.push_back({x.t, stateOf(x)});
        };
        g.aim = glm::vec3(0, 0, -1);
        g.run(60.0f, climbOut, 1000.0f);
        auto dive = [&](Sim& x) {
            x.aim = glm::normalize(glm::vec3(0.0f, -0.7f, -1.0f));
            if (n++ % 2 == 0) crash.push_back({x.t, stateOf(x)});
        };
        crash = takeoff;
        g.run(40.0f, dive, 1000.0f);
        std::printf("  (takeoff and climb to %.0f m; then a dive into the ground%s)\n", takeoff.back().second.position.y,
                    g.airplane->telemetry().lastImpact > 0.0f ? ", crashed" : " (didn't crash?)");
        run("takeoff and climb, honest", takeoff, honest);
        FlightCheck f;
        f.limits = limits;
        double distrusted = 0.0, impact = -1.0;
        for (size_t i = 0; i < crash.size(); ++i) {
            f.state(crash[i].first, crash[i].second);
            if (impact < 0.0 && i && crash[i].second.position.y < 3.0f && crash[i - 1].second.velocity.y < -10.0f) impact = crash[i].first;
            if (i && !f.trusted(crash[i].first)) distrusted += crash[i].first - crash[i - 1].first;
        }
        // (A crash may cost a little trust right after it; the flight before it none.)
        const bool ok = distrusted < 15.0;
        std::printf("  %-34s %s: %3d impossible moves, distrusted %.1f s in all%s%s\n", "takeoff, climb, crash", ok ? "ok  " : "FAIL",
                    f.violations(), distrusted, f.violations() ? (" (last: " + f.lastViolation() + ")").c_str() : "",
                    impact >= 0.0 ? "" : " [no impact seen]");
        fails += ok ? 0 : 1;
    }
    if (bot.size() < 1000) {
        std::puts("FAIL: the bot's flight is too short to doctor");
        return 1;
    }
    const double t0 = 20.0;
    auto doctor = [&](auto change) {
        Track out = bot;
        size_t i0 = 0;
        while (i0 < out.size() && out[i0].first < t0) ++i0;
        const NetTransform base = out[i0].second;
        for (size_t i = i0; i < out.size(); ++i) change(out[i].first - t0, base, out[i].second);
        return out;
    };
    run("speed hack (x1.5 from 20 s)", doctor([](double, const NetTransform& b, NetTransform& x) {
            x.position = b.position + (x.position - b.position) * 1.5f;
            x.velocity *= 1.5f;
        }), sustained);
    run("teleport (200 m at 20 s)", doctor([](double, const NetTransform&, NetTransform& x) { x.position += glm::vec3(200, 0, 0); }), oneOff);
    run("climb +40 m/s (from 20 s)", doctor([](double dt, const NetTransform&, NetTransform& x) {
            x.position.y += float(40.0 * dt);
            x.velocity.y += 40.0f;
        }), sustained);
    // Flat turn: from its state at 20 s, a level circle at 60 deg/s with the wings level (no bank).
    {
        Track out;
        for (const auto& e : bot)
            if (e.first < t0) out.push_back(e);
        const NetTransform b = out.back().second;
        const float speed = std::max(glm::length(glm::vec3(b.velocity.x, 0, b.velocity.z)), 40.0f), w = 1.05f;
        const float h0 = std::atan2(b.velocity.x, -b.velocity.z), r = speed / w;
        for (double dt = 1.0 / 30.0; dt < 6.0; dt += 1.0 / 30.0) {
            const float h = h0 + w * float(dt);
            NetTransform x;
            const glm::vec3 fwd(std::sin(h), 0.0f, -std::cos(h)), right(std::cos(h), 0.0f, std::sin(h));
            const glm::vec3 center = b.position + glm::vec3(std::cos(h0), 0.0f, std::sin(h0)) * r;
            x.position = center - right * r;
            x.velocity = fwd * speed;
            x.rotation = glm::quatLookAt(fwd, glm::vec3(0, 1, 0));
            x.angularVelocity = glm::vec3(0.0f, -w, 0.0f);
            out.push_back({t0 + dt, x});
        }
        run("flat turn (60 deg/s, no bank)", out, sustained);
    }
    std::puts(fails ? "flightcheck: FAILED" : "flightcheck: ok");
    return fails;
}

} // namespace

int main(int argc, char** argv) {
    const char* only = argc > 1 ? argv[1] : nullptr;
    auto want = [&](const char* n) { return !only || std::strcmp(only, n) == 0; };
    if (want("trim")) trim();
    if (want("takeoff")) takeoff();
    if (want("stall")) stall();
    if (want("roll")) roll();
    if (want("damage")) damage();
    if (want("rolls")) rolls();
    if (want("inverted")) inverted();
    if (want("barrel")) barrel();
    if (want("invaim")) invertedAim();
    if (want("track")) { track(); track(8.0f); }
    if (want("settle")) settle();
    if (want("drag")) drag();
    if (want("keys")) keys();
    if (want("rollclimb")) rollClimb();
    if (want("rollfeel")) rollFeel();
    if (want("settle1")) settleOne();
    if (want("step5")) step5();
    if (want("step5r")) step5r();
    if (want("offset")) offset();
    if (want("reverse")) reverse();
    if (only && std::strcmp(only, "offset1") == 0) offsetOne();
    if (want("aim")) aim();
    if (want("turn")) turn();
    if (want("climb")) climb();
    // Guns (only on request): ballistics | lead | gunnery | dogfight | hit | mp; and teardown.
    auto only_ = [&](const char* n) { return only && std::strcmp(only, n) == 0; };
    if (only_("hit")) {
        hitTest({56.5f, 14.5f, 38.5f}, "cabin");
        hitTest({15.5f, 10.5f, 35.5f}, "left outer wing");
    }
    if (only_("mp")) return multiplayerTest();
    if (only_("flightcheck")) return flightCheckTest();
    if (only_("teardown")) { // a scene without its ground plane (the game's, on a terrain map) used to crash when destroyed
        {
            Scene s;
            s.physics().setGroundPlane(false);
            s.fixedUpdate(1.0f / 60.0f);
        }
        std::puts("teardown: ok");
        return 0;
    }
    if (only_("ballistics")) ballisticsTable();
    if (only_("lead")) leadTest();
    if (only_("gunnery")) gunnery(false, 90.0f);
    if (only_("dogfight")) gunnery(true, 150.0f);
}
