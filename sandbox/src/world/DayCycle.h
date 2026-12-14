#pragma once
#include <glm/glm.hpp>

namespace game {

// The time of day. The hour runs from `since` at `hoursPerSecond` (0: the clock is stopped), on
// whatever clock the caller times it with: in multiplayer the host's (NetSession::time()), so every
// player sees the same sky without the hour being sent again.
struct DayClock {
    double hour = 10.0;          // 0..24 at `since`
    double since = 0.0;          // s, on the clock it is timed with
    float hoursPerSecond = 1.0f / 60.0f; // a game hour a minute: a 24 minute day

    double hourAt(double t) const;
    // Sets the hour now, keeping the speed.
    void set(double newHour, double now);
    // Changes the speed now, keeping the hour.
    void setSpeed(float newHoursPerSecond, double now);
    // Minutes of real time a whole day takes (0: stopped).
    float dayMinutes() const { return hoursPerSecond > 0.0f ? 24.0f / (hoursPerSecond * 60.0f) : 0.0f; }
    static float speedForDay(float minutes) { return minutes > 0.0f ? 24.0f / (minutes * 60.0f) : 0.0f; }
};

// How the sky looks at an hour: what lights the world (the sun by day, the moon by night) and the
// sky's colors. The sun crosses the sky as it would at 40 degrees north in early summer (it rises
// at about 5:00 in the east, stands 65 degrees high at noon in the south, sets at about 19:00);
// heading convention: north = -Z, east = +X.
struct SkyLight {
    glm::vec3 lightDirection{0.0f, 1.0f, 0.0f}; // toward the sun, or the moon when the sun is down
    glm::vec3 lightColor{0.0f};
    glm::vec3 skyColor{0.0f}, horizonColor{0.0f}, groundBounceColor{0.0f};
    float sunElevation = 0.0f; // sine of the sun's height above the horizon (negative: below it)
    bool moon = false;         // the light is the moon's
    bool night() const { return sunElevation < -0.1f; } // sun more than ~6 degrees down
};

// The direction moves in steps of a game minute (a quarter of a degree): the shadow caches and the
// clouds' lighting are only redrawn when it moves, not every frame. Colors change smoothly.
SkyLight skyAt(double hour);

// Hours that look like day and like night (what the night switch jumps to).
inline constexpr double kDayHour = 10.0, kNightHour = 23.0;

} // namespace game
