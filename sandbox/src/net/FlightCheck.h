#pragma once
#include "voxel/net/NetSession.h"
#include <deque>
#include <functional>
#include <string>
#include <glm/glm.hpp>

namespace game {

struct AirplaneSpec;

// What an airplane can do, physically: the bounds a reported flight must stay within.
struct FlightLimits {
    float powerPerMass = 220.0f;  // W/kg: how fast its energy (height and speed) can grow
    float thrustAccel = 4.8f;     // m/s^2: static thrust / mass
    float aeroPerQ = 0.04f;       // m/s^2 per Pa of dynamic pressure: the most lift and drag can push
    float sideAeroPerQ = 0.008f;  // ... and sideways (along its wings: the fin, the body's side)
    float minDragPerQ = 0.0005f;  // m/s^2 per Pa: the least drag it has (all zero-lift drag, nose on)
    float maxSpeed = 260.0f;      // m/s
    float maxSpin = 10.0f;        // rad/s
    float comOffset = 1.5f;       // m: the reported point (its grid center) from its center of mass, at most
    // Slack for measurement (states ~30 a second, the clock, rounding).
    float accelSlack = 15.0f;     // m/s^2
    float energySlack = 150.0f;   // J/kg over the 1 s energy window (transients)
    float energyCredit = 300.0f;  // J/kg the energy account may bank (unused engine power) ...
    float energyDebtSlack = 100.0f; // ... and the debt it may run (measuring) before it's energy it can't have
    float positionSlack = 1.5f;   // m per state
    float rotationSlack = 0.12f;  // rad per state
    float belowGround = 5.0f;     // m under the ground before it counts
    // Judgement: each violation adds to a suspicion that fades; over the limit it isn't trusted.
    float suspicionLimit = 3.0f;
    float suspicionFade = 0.5f;   // per second
    float distrustTime = 10.0f;   // s it stays untrusted after the suspicion went over
    // From an airplane's description (its engine, mass, surfaces, body drag).
    static FlightLimits forAirplane(const AirplaneSpec& spec);
};

// Checks the flight of one airplane, as its owner reports it, state by state: is it a flight that
// airplane could fly? (It is how a host keeps players from lying about where they are: a flight
// that passes is one the airplane could have flown, which is as good as flying it.)
//   - consistency: the position moves as the reported velocity says, the rotation as the reported spin;
//   - energy: height plus speed grows no faster than the engine can give;
//   - forces: beyond gravity it accelerates no harder than its wings and body can push at that speed
//     and air density, plus thrust (crashes and collisions break this once: that alone is forgiven);
//   - spin and speed within bounds; not flying under the ground.
class FlightCheck {
public:
    FlightLimits limits;
    std::function<float(float x, float z)> groundHeight; // optional

    // A new state (times increasing).
    void state(double t, const voxel::net::NetTransform& s);
    bool trusted(double now) const { return now >= m_distrustUntil; }
    float suspicion() const { return m_suspicion; }
    int violations() const { return m_violations; }
    const std::string& lastViolation() const { return m_why; }
    // Diagnostics: the most energy gained in a second beyond what the airplane can give (before the
    // slack), and the lowest its energy account went (J/kg): how close a flight came.
    float worstEnergy() const { return m_worstEnergy; }
    float lowestAccount() const { return m_lowestAccount; }
    bool inEnergyDebt() const { return m_inDebt; }

private:
    void violation(double t, float weight, const std::string& why);
    struct Sample {
        double t;
        voxel::net::NetTransform s;
    };
    std::deque<Sample> m_samples; // the last ~5.5 s
    float m_suspicion = 0.0f;
    double m_suspicionTime = 0.0;
    double m_distrustUntil = -1e9;
    double m_nextForceCheck = -1e9, m_nextEnergyCheck = -1e9;
    float m_account = 1e9f;       // J/kg: the energy account (see state()); starts full (the first state caps it)
    bool m_inDebt = false;
    float m_worstEnergy = -1e9f, m_lowestAccount = 1e9f;
    int m_violations = 0;
    std::string m_why;
};

} // namespace game
