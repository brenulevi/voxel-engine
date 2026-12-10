#pragma once
#include "voxel/vehicles/Airplane.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <optional>

struct ImDrawList;

// Fighter-style head-up display, drawn with ImGui's draw list as green strokes (its own stroke
// font, no textures). The pitch ladder, horizon, flight path marker and nose symbol are conformal:
// they are projected through the camera, so they sit on the real horizon and the real flight path
// whatever the chase camera does. Speed, altitude, heading tape and the rest are fixed on screen.
//
// Mouse aim is part of it: the aim circle (where the airplane is told to fly) and the waterline
// "W" (where the nose points) are HUD symbols, and the aim's heading is a bug on the heading tape.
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
    glm::vec3 cameraPosition{0.0f};
    glm::vec2 screen{1.0f};  // window size, in ImGui's coordinates
    glm::quat planeRotation{1.0f, 0.0f, 0.0f, 0.0f};
    voxel::AirplaneTelemetry telemetry;
    voxel::AirplaneControls surfaces;   // throttle, flaps, brakes as they are now
    std::optional<glm::vec3> aim;       // mouse-aim direction, when mouse aim is on
    double time = 0.0;                  // seconds, for flashing warnings
    bool autopilot = false;
};

class FighterHud {
public:
    FighterHudSettings settings;
    void draw(ImDrawList* dl, const FighterHudInput& in);
    void settingsUi(); // ImGui widgets for the settings (inside an open window)
};
