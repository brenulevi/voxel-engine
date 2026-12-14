#include "world/DayCycle.h"
#include <algorithm>
#include <cmath>

namespace game {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kLatitude = 40.0 * kPi / 180.0;
constexpr double kDeclination = 15.0 * kPi / 180.0; // early summer: long days
// At 10:00 the sun is where the renderer's default sun was (0.45, 0.8, 0.35).

double wrapHour(double h) {
    h = std::fmod(h, 24.0);
    return h < 0.0 ? h + 24.0 : h;
}

// Toward the sun at an hour (x = east, y = up, z = south).
glm::vec3 sunDirection(double hour) {
    const double H = (hour - 12.0) / 24.0 * 2.0 * kPi; // hour angle
    const double sl = std::sin(kLatitude), cl = std::cos(kLatitude);
    const double sd = std::sin(kDeclination), cd = std::cos(kDeclination);
    const double up = sl * sd + cl * cd * std::cos(H);
    const double east = -cd * std::sin(H);
    const double north = cl * sd - sl * cd * std::cos(H);
    return glm::normalize(glm::vec3(float(east), float(up), float(-north)));
}

float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
glm::vec3 mix(glm::vec3 a, glm::vec3 b, float t) { return a + (b - a) * t; }

// Colors (linear HDR). Day: the renderer's defaults; night: moonlight.
const glm::vec3 kDaySun{2.4f, 2.2f, 1.95f}, kLowSun{1.7f, 0.85f, 0.35f}, kMoon{0.04f, 0.05f, 0.08f};
const glm::vec3 kDaySky{0.22f, 0.42f, 0.85f}, kDuskSky{0.05f, 0.08f, 0.2f}, kNightSky{0.004f, 0.007f, 0.02f};
const glm::vec3 kDayHorizon{0.55f, 0.65f, 0.80f}, kDuskHorizon{0.4f, 0.24f, 0.13f}, kNightHorizon{0.012f, 0.016f, 0.03f};
const glm::vec3 kDayBounce{0.16f, 0.14f, 0.12f}, kNightBounce{0.003f, 0.003f, 0.004f};
// The light switches from the sun to the moon when the sun is this far down (sine of its height):
// both are dark there, so the jump doesn't show.
constexpr float kSwitch = -0.035f;
} // namespace

double DayClock::hourAt(double t) const { return wrapHour(hour + (t - since) * double(hoursPerSecond)); }

void DayClock::set(double newHour, double now) {
    hour = wrapHour(newHour);
    since = now;
}

void DayClock::setSpeed(float newHoursPerSecond, double now) {
    hour = hourAt(now);
    since = now;
    hoursPerSecond = std::max(newHoursPerSecond, 0.0f);
}

SkyLight skyAt(double hour) {
    hour = wrapHour(hour);
    SkyLight s;
    const float e = sunDirection(hour).y; // smooth, for the colors
    s.sunElevation = e;

    // The direction in game-minute steps.
    const glm::vec3 sun = sunDirection(std::floor(hour * 60.0) / 60.0);
    s.moon = e < kSwitch;
    if (!s.moon) {
        const float warm = 1.0f - smooth(0.02f, 0.4f, e); // low sun: through more air, redder
        s.lightDirection = sun;
        s.lightColor = mix(kDaySun, kLowSun, warm) * smooth(kSwitch, 0.06f, e);
    } else {
        s.lightDirection = -sun; // the moon, opposite the sun: highest at midnight
        s.lightColor = kMoon * smooth(-kSwitch, 0.15f, -e);
    }

    // Sky: night -> twilight while the sun comes up to the horizon, twilight -> day as it climbs.
    const float dawn = smooth(-0.2f, -0.02f, e), day = smooth(-0.02f, 0.3f, e);
    s.skyColor = mix(mix(kNightSky, kDuskSky, dawn), kDaySky, day);
    const float glow = smooth(-0.18f, 0.0f, e), horizonDay = smooth(0.0f, 0.3f, e);
    s.horizonColor = mix(mix(kNightHorizon, kDuskHorizon, glow), kDayHorizon, horizonDay);
    s.groundBounceColor = mix(kNightBounce, kDayBounce, smooth(-0.1f, 0.3f, e));
    return s;
}

} // namespace game
