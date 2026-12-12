// Headless flight-model checks: no window, just the Scene, Jolt and the airplane.
//   flighttest            all scenarios
//   flighttest <name>     one of: trim, takeoff, stall, roll, rolls, inverted, barrel, invaim, track, settle, rollclimb, damage, aim, turn, climb
#include "MouseAimPilot.h"
#include "vehicles/Airplane.h"
#include <optional>
#include "voxel/world/Scene.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <functional>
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
    float keyRoll = 0.0f, keyPitch = 0.0f; // held stick keys on top of mouse aim (override the pilot)
    bool wasManual = false, pitchUsed = false;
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
    }
    void run(float seconds, const std::function<void(Sim&)>& pilot, float logEvery = 2.0f) {
        const float dt = 1.0f / 60.0f;
        float nextLog = t;
        for (float end = t + seconds; t < end; t += dt) {
            if (pilot) pilot(*this);
            if (aim) {
                auto& ph = scene.physics();
                MouseAimPilot::State st;
                st.rotation = plane->rotation;
                st.angularVelocity = glm::inverse(plane->rotation) * ph.angularVelocity(plane->physicsBody);
                st.velocity = ph.linearVelocity(plane->physicsBody);
                const bool mp = std::abs(keyPitch) > 0.01f, mr = std::abs(keyRoll) > 0.01f;
                // As the game: on letting go, the aim moves to the nose after a manual pull or push,
                // or when the nose is far from it.
                const glm::vec3 nose = plane->rotation * glm::vec3(0, 0, -1);
                if (wasManual && !mp && !mr && (pitchUsed || glm::dot(nose, glm::normalize(*aim)) < std::cos(0.12f))) aim = nose;
                pitchUsed = (pitchUsed && (mp || mr)) || mp;
                wasManual = mp || mr;
                const AirplaneControls c = this->pilot.fly(st, *aim, dt, {.pitch = mp, .roll = mr});
                airplane->controls.pitch = mp ? keyPitch : c.pitch;
                airplane->controls.roll = mr ? keyRoll : c.roll;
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
    s.run(5.0f, [&](Sim& x) { minAbsBank = std::min(minAbsBank, std::abs(x.airplane->telemetry().bank)); }, 0.5f);
    std::printf("closest to upright while pulling down: %.0f deg of bank (180 = stayed inverted)\n", glm::degrees(minAbsBank));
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

// Settling: still aims a few degrees off the nose, all around it, from level flight. It should get
// there and stop, not rock its wings left and right around the aim.
void settleOne() {
    Sim s({0, 1500, 0}, 60.0f, 0.8f);
    const float a = glm::radians(45.0f), o = glm::radians(15.0f);
    s.aim = glm::normalize(glm::vec3(std::sin(o) * std::sin(a), std::sin(o) * std::cos(a), -std::cos(o)));
    s.run(12.0f, nullptr, 0.25f);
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
                std::printf("  t=%.1f bank=%5.1f pitch=%5.1f aoa=%5.1f alt=%6.1f stick p=%5.2f r=%5.2f y=%5.2f rollErr=%5.1f gate=%4.2f pErr=%5.1f trim=%5.2f slip=%5.1f\n", s.t,
                    glm::degrees(tm.bank), glm::degrees(tm.pitch), glm::degrees(tm.angleOfAttack), tm.altitude, c.pitch, c.roll, c.yaw,
                    glm::degrees(s.pilot.lastRollError), s.pilot.lastPullGate, glm::degrees(s.pilot.lastPitchError), s.pilot.lastPitchTrim,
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
    if (want("rollclimb")) rollClimb();
    if (want("settle1")) settleOne();
    if (want("step5")) step5();
    if (want("step5r")) step5r();
    if (want("aim")) aim();
    if (want("turn")) turn();
    if (want("climb")) climb();
}
