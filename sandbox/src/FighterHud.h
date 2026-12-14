#pragma once
#include "combat/Combat.h"
#include "vehicles/Airplane.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <optional>

struct ImDrawList;

// Fighter-style head-up display: green line-art drawn with the engine's VectorCanvas and stroke
// font (voxel/ui), no textures. The pitch ladder, horizon, flight path marker and nose cross are
// conformal: they are projected through the camera, so they sit on the real horizon and the real
// flight path whatever the chase camera does. Speed, altitude, heading tape and the rest are fixed on screen.
//
// Mouse aim is part of it: the aim circle (where the airplane is told to fly) and the nose cross
// (where the nose points) are HUD symbols, and the aim's heading is a bug on the heading tape.
//
// Guns (combat): the nose cross is the gun boresight. The target sits in a designator box with its
// range beside it; off screen, an arrow at the edge points to it. Its name, range, closure, aspect
// and what is left of it are in the target data block, lower right. The lead computing
// sight's pipper shows where the nose must point for the rounds to meet the target (time of flight,
// drop and the target's motion solved): put the nose cross in it and fire. A ring around the pipper
// unwinds with range (a full ring is 1200 m, the tick is the effective range); SHOOT shows when the
// nose is in the pipper and the target in range. Other airplanes are small diamonds.
struct FighterHudSettings {
    bool enabled = true;
    glm::vec3 color{0.35f, 1.0f, 0.45f};
    float brightness = 1.0f;  // alpha of the symbology
    float scale = 1.0f;       // size of the symbols and text, relative to the screen height
    bool shadow = true;       // dark outline under the strokes, to read them against bright sky
    bool ladder = true;
};

struct FighterHudInput {
    glm::mat4 viewProj{1.0f};
    glm::vec2 screen{1.0f};  // window size, in ImGui's coordinates
    glm::quat planeRotation{1.0f, 0.0f, 0.0f, 0.0f};
    game::AirplaneTelemetry telemetry;
    game::AirplaneControls surfaces;   // throttle, flaps, brakes as they are now
    std::optional<glm::vec3> aim;       // mouse-aim direction, when mouse aim is on
    double time = 0.0;                  // seconds, for flashing warnings
    bool autopilot = false;
    const game::CombatHud* combat = nullptr; // guns, target and sight (null: none)
};

class FighterHud {
public:
    FighterHudSettings settings;
    void draw(ImDrawList* dl, const FighterHudInput& in);
    void settingsUi(); // ImGui widgets for the settings (inside an open window)
};
