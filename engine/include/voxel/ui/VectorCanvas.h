#pragma once
#include "voxel/ui/StrokeFont.h"
#include <glm/glm.hpp>
#include <string_view>
#include <vector>

struct ImDrawList;

namespace voxel::ui {

// Line-art drawing on the screen: lines, dashes, circles, arcs, boxes and stroke-font text,
// collected during the frame and drawn in one go onto an ImGui draw list. Made for head-up
// displays: everything can get a dark outline, drawn in a pass under all the strokes so an
// outline never covers another symbol's line.
//
// Coordinates are screen pixels (ImGui's), y down. Color, width and clip rectangle are state:
// they apply to the strokes added after they're set.
class VectorCanvas {
public:
    struct Outline {
        bool enabled = true;
        glm::vec4 color{0.0f, 0.0f, 0.0f, 0.43f}; // alpha is multiplied by each stroke's alpha
        float extraWidth = 2.5f;                  // pixels wider than the stroke
    } outline;

    const StrokeFont* font = &StrokeFont::standard();

    void setColor(glm::vec4 rgba) { m_color = rgba; }
    void setWidth(float pixels) { m_width = pixels; }
    glm::vec4 color() const { return m_color; }
    float width() const { return m_width; }
    // Strokes added until popClip are clipped to this rectangle (inside the enclosing one).
    void pushClip(glm::vec2 min, glm::vec2 max);
    void popClip();

    void line(glm::vec2 a, glm::vec2 b);
    void polyline(std::vector<glm::vec2> points, bool closed = false);
    void dashedLine(glm::vec2 a, glm::vec2 b, float dash, float gap);
    void circle(glm::vec2 center, float radius, int segments = 0); // 0: from the radius
    // Angles in radians, 0 = +x, growing clockwise on screen (y down).
    void arc(glm::vec2 center, float radius, float fromAngle, float toAngle, int segments = 0);
    void rect(glm::vec2 min, glm::vec2 max);
    // See StrokeFont::layout for anchor, align and angle.
    void text(glm::vec2 anchor, std::string_view utf8, float capHeight, float align = 0.0f, float angle = 0.0f);
    float textWidth(std::string_view utf8, float capHeight) const { return font->textWidth(utf8, capHeight); }

    // Draws everything added since the last draw (outlines first), then clears.
    void draw(ImDrawList* drawList);
    void clear();
    bool empty() const { return m_strokes.empty(); }

private:
    struct Stroke {
        std::vector<glm::vec2> points;
        bool closed = false;
        glm::vec4 color{1.0f};
        float width = 1.5f;
        int clip = -1; // index into m_clips, -1 = none
    };
    std::vector<Stroke> m_strokes;
    std::vector<glm::vec4> m_clips; // min.xy, max.xy
    std::vector<int> m_clipStack;
    glm::vec4 m_color{1.0f};
    float m_width = 1.5f;
};

// World to screen for drawing over the 3D view.
struct ScreenProjection {
    glm::mat4 viewProj{1.0f};
    glm::vec2 size{1.0f};  // screen size in the canvas' units (ImGui's window size)

    // False behind the camera (or absurdly far off screen).
    bool point(glm::vec3 world, glm::vec2& screen) const;
    // A direction seen from the camera, at infinity (no parallax): the horizon, a flight path, a star.
    bool direction(glm::vec3 dir, glm::vec2& screen) const;
};

} // namespace voxel::ui
