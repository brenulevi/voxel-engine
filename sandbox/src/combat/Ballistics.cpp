#include "combat/Ballistics.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace game::ballistics {

namespace {

// The G1 standard drag function (Mach, Cd), as tabulated for ballistic calculators.
constexpr float kG1[][2] = {
    {0.00f, 0.2629f}, {0.05f, 0.2558f}, {0.10f, 0.2487f}, {0.15f, 0.2413f}, {0.20f, 0.2344f}, {0.25f, 0.2278f},
    {0.30f, 0.2214f}, {0.35f, 0.2155f}, {0.40f, 0.2104f}, {0.45f, 0.2061f}, {0.50f, 0.2032f}, {0.55f, 0.2020f},
    {0.60f, 0.2034f}, {0.70f, 0.2165f}, {0.725f, 0.2230f}, {0.75f, 0.2313f}, {0.775f, 0.2417f}, {0.80f, 0.2546f},
    {0.825f, 0.2706f}, {0.85f, 0.2901f}, {0.875f, 0.3136f}, {0.90f, 0.3415f}, {0.925f, 0.3734f}, {0.95f, 0.4084f},
    {0.975f, 0.4448f}, {1.00f, 0.4805f}, {1.025f, 0.5136f}, {1.05f, 0.5427f}, {1.075f, 0.5677f}, {1.10f, 0.5883f},
    {1.125f, 0.6053f}, {1.15f, 0.6191f}, {1.20f, 0.6393f}, {1.25f, 0.6518f}, {1.30f, 0.6589f}, {1.35f, 0.6621f},
    {1.40f, 0.6625f}, {1.45f, 0.6607f}, {1.50f, 0.6573f}, {1.55f, 0.6528f}, {1.60f, 0.6474f}, {1.65f, 0.6413f},
    {1.70f, 0.6347f}, {1.75f, 0.6280f}, {1.80f, 0.6210f}, {1.85f, 0.6141f}, {1.90f, 0.6072f}, {1.95f, 0.6003f},
    {2.00f, 0.5934f}, {2.05f, 0.5867f}, {2.10f, 0.5804f}, {2.15f, 0.5743f}, {2.20f, 0.5685f}, {2.25f, 0.5630f},
    {2.30f, 0.5577f}, {2.35f, 0.5527f}, {2.40f, 0.5481f}, {2.45f, 0.5438f}, {2.50f, 0.5397f}, {2.60f, 0.5325f},
    {2.70f, 0.5264f}, {2.80f, 0.5211f}, {2.90f, 0.5168f}, {3.00f, 0.5133f}, {3.10f, 0.5105f}, {3.20f, 0.5084f},
    {3.30f, 0.5067f}, {3.40f, 0.5054f}, {3.50f, 0.5040f}, {4.00f, 0.4990f}, {5.00f, 0.4870f},
};

constexpr float kKgPerM2PerLbPerIn2 = 703.0696f; // ballistic coefficient units
constexpr float kPi = 3.14159265f;

} // namespace

float airDensity(float altitude) {
    const float h = std::clamp(altitude, -500.0f, 20000.0f);
    if (h <= 11000.0f) {
        const float t = 1.0f - 0.0065f * h / 288.15f;
        return 1.225f * std::pow(t, 4.2559f);
    }
    return 0.36392f * std::exp(-(h - 11000.0f) / 6341.6f); // isothermal layer above the tropopause
}

float speedOfSound(float altitude) {
    const float temperature = std::max(288.15f - 0.0065f * std::max(altitude, -500.0f), 216.65f);
    return std::sqrt(1.4f * 287.05f * temperature);
}

float dragG1(float mach) {
    constexpr int n = int(std::size(kG1));
    if (mach <= kG1[0][0]) return kG1[0][1];
    if (mach >= kG1[n - 1][0]) return kG1[n - 1][1];
    int hi = 1;
    while (kG1[hi][0] < mach) ++hi;
    const float* a = kG1[hi - 1];
    const float* b = kG1[hi];
    return a[1] + (b[1] - a[1]) * (mach - a[0]) / (b[0] - a[0]);
}

// a = 1/2 rho v^2 Cd A / m with Cd = i * Cd_G1, A = pi d^2 / 4 and BC = m / (i d^2): the caliber
// cancels out, a = rho v^2 Cd_G1 pi / (8 BC).
glm::vec3 dragAcceleration(const BulletSpec& b, glm::vec3 velocity, float altitude) {
    const float speed = glm::length(velocity);
    if (speed < 1e-3f) return glm::vec3(0.0f);
    const float bc = std::max(b.ballisticCoefficient, 0.01f) * kKgPerM2PerLbPerIn2;
    const float k = airDensity(altitude) * dragG1(speed / speedOfSound(altitude)) * kPi / (8.0f * bc);
    return -velocity * (k * speed);
}

void step(const BulletSpec& b, glm::vec3& p, glm::vec3& v, float dt) {
    const glm::vec3 g(0.0f, -kGravity, 0.0f);
    const glm::vec3 a1 = g + dragAcceleration(b, v, p.y);
    const glm::vec3 vMid = v + a1 * (0.5f * dt);
    const glm::vec3 pMid = p + v * (0.5f * dt);
    const glm::vec3 a2 = g + dragAcceleration(b, vMid, pMid.y);
    p += vMid * dt;
    v += a2 * dt;
}

LeadSolution solveLead(const BulletSpec& b, const LeadInput& in) {
    LeadSolution out;
    auto target = [&](float t) { return in.targetPos + in.targetVel * t + in.targetAccel * (0.5f * t * t); };
    glm::vec3 toTarget = in.targetPos - in.origin;
    if (glm::dot(toTarget, toTarget) < 1.0f) return out;
    glm::vec3 dir = glm::normalize(toTarget);
    const int maxSteps = std::max(1, int(in.maxTime / in.dt));
    for (int iter = 0; iter < 16; ++iter) {
        // Fly a round along dir until it is as far out as the target is at that moment.
        glm::vec3 p = in.origin, v = in.shooterVelocity + dir * b.muzzleVelocity;
        float t = 0.0f;
        float prevGap = -glm::length(target(0.0f) - in.origin);
        glm::vec3 prevP = p;
        bool crossed = false;
        float tHit = 0.0f;
        glm::vec3 bulletAt(0.0f);
        for (int i = 0; i < maxSteps; ++i) {
            prevP = p;
            step(b, p, v, in.dt);
            t += in.dt;
            const float gap = glm::length(p - in.origin) - glm::length(target(t) - in.origin);
            if (gap >= 0.0f) {
                const float f = prevGap < gap ? -prevGap / (gap - prevGap) : 1.0f; // where in the step it crossed
                tHit = t - in.dt * (1.0f - f);
                bulletAt = glm::mix(prevP, p, f);
                crossed = true;
                break;
            }
            if (glm::length(v) < b.minSpeed) break; // spent before it gets there
            prevGap = gap;
        }
        if (!crossed) return out;
        const glm::vec3 meet = target(tHit);
        const glm::vec3 miss = meet - bulletAt;
        out.timeOfFlight = tHit;
        out.impactPoint = meet;
        out.impactSpeed = glm::length(v);
        out.miss = glm::length(miss);
        out.direction = dir;
        if (out.miss < 0.02f) {
            out.valid = true;
            return out;
        }
        // Aim that much further over: the round's path moves (nearly) with the aim point.
        const glm::vec3 aimPoint = in.origin + dir * glm::length(meet - in.origin) + miss;
        dir = glm::normalize(aimPoint - in.origin);
    }
    out.direction = dir;
    out.valid = out.miss < 0.5f; // close enough to be worth showing
    return out;
}

} // namespace game::ballistics
