#include "voxel/ui/VectorCanvas.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace voxel::ui {

namespace {
constexpr float kTwoPi = 6.28318531f;

int segmentsFor(float radius, float angle) {
    return std::clamp(int(std::ceil(std::abs(angle) * std::sqrt(std::max(radius, 1.0f)) * 1.1f)), 6, 128);
}
ImU32 toImColor(glm::vec4 c) {
    c = glm::clamp(c, 0.0f, 1.0f);
    return IM_COL32(int(c.r * 255.0f + 0.5f), int(c.g * 255.0f + 0.5f), int(c.b * 255.0f + 0.5f), int(c.a * 255.0f + 0.5f));
}
} // namespace

void VectorCanvas::pushClip(glm::vec2 min, glm::vec2 max) {
    glm::vec4 r(min, max);
    if (!m_clipStack.empty()) { // inside the enclosing clip
        const glm::vec4 o = m_clips[size_t(m_clipStack.back())];
        r = glm::vec4(glm::max(glm::vec2(r), glm::vec2(o)), glm::min(glm::vec2(r.z, r.w), glm::vec2(o.z, o.w)));
    }
    m_clips.push_back(r);
    m_clipStack.push_back(int(m_clips.size()) - 1);
}

void VectorCanvas::popClip() {
    if (!m_clipStack.empty()) m_clipStack.pop_back();
}

void VectorCanvas::polyline(std::vector<glm::vec2> points, bool closed) {
    if (points.size() < 2) return;
    m_strokes.push_back({std::move(points), closed, m_color, m_width, m_clipStack.empty() ? -1 : m_clipStack.back()});
}

void VectorCanvas::line(glm::vec2 a, glm::vec2 b) { polyline({a, b}); }

void VectorCanvas::dashedLine(glm::vec2 a, glm::vec2 b, float dash, float gap) {
    const float len = glm::length(b - a);
    if (len < 1e-4f || dash <= 0.0f) return;
    const glm::vec2 d = (b - a) / len;
    for (float s = 0.0f; s < len; s += dash + std::max(gap, 0.0f)) line(a + d * s, a + d * std::min(s + dash, len));
}

void VectorCanvas::circle(glm::vec2 center, float radius, int segments) {
    if (segments <= 0) segments = segmentsFor(radius, kTwoPi);
    std::vector<glm::vec2> p;
    p.reserve(size_t(segments));
    for (int i = 0; i < segments; ++i) {
        const float a = float(i) / float(segments) * kTwoPi;
        p.push_back(center + glm::vec2(std::cos(a), std::sin(a)) * radius);
    }
    polyline(std::move(p), true);
}

void VectorCanvas::arc(glm::vec2 center, float radius, float fromAngle, float toAngle, int segments) {
    if (segments <= 0) segments = segmentsFor(radius, toAngle - fromAngle);
    std::vector<glm::vec2> p;
    p.reserve(size_t(segments) + 1);
    for (int i = 0; i <= segments; ++i) {
        const float a = fromAngle + (toAngle - fromAngle) * float(i) / float(segments);
        p.push_back(center + glm::vec2(std::cos(a), std::sin(a)) * radius);
    }
    polyline(std::move(p));
}

void VectorCanvas::rect(glm::vec2 min, glm::vec2 max) { polyline({min, {max.x, min.y}, max, {min.x, max.y}}, true); }

void VectorCanvas::text(glm::vec2 anchor, std::string_view utf8, float capHeight, float align, float angle) {
    font->layout(utf8, anchor, capHeight, align, angle, [&](StrokeFont::Polyline&& p) { polyline(std::move(p)); });
}

void VectorCanvas::draw(ImDrawList* dl) {
    // Strokes keep their order; ImGui merges consecutive ones that share a clip rectangle.
    auto pass = [&](bool outlinePass) {
        int clip = -2;
        for (const Stroke& s : m_strokes) {
            if (s.clip != clip) {
                if (clip >= 0) dl->PopClipRect();
                clip = s.clip;
                if (clip >= 0) {
                    const glm::vec4 r = m_clips[size_t(clip)];
                    dl->PushClipRect(ImVec2(r.x, r.y), ImVec2(r.z, r.w), true);
                }
            }
            const ImU32 col = outlinePass ? toImColor(glm::vec4(glm::vec3(outline.color), outline.color.a * s.color.a))
                                          : toImColor(s.color);
            const float w = outlinePass ? s.width + outline.extraWidth : s.width;
            dl->AddPolyline(reinterpret_cast<const ImVec2*>(s.points.data()), int(s.points.size()), col,
                            s.closed ? ImDrawFlags_Closed : ImDrawFlags_None, w);
        }
        if (clip >= 0) dl->PopClipRect();
    };
    static_assert(sizeof(glm::vec2) == sizeof(ImVec2), "glm::vec2 and ImVec2 must have the same layout");
    if (outline.enabled && outline.color.a > 0.0f) pass(true);
    pass(false);
    clear();
}

void VectorCanvas::clear() {
    m_strokes.clear();
    m_clips.clear();
    m_clipStack.clear();
}

bool ScreenProjection::point(glm::vec3 world, glm::vec2& screen) const {
    const glm::vec4 c = viewProj * glm::vec4(world, 1.0f);
    if (c.w <= 1e-5f) return false;
    screen = glm::vec2((c.x / c.w * 0.5f + 0.5f) * size.x, (0.5f - c.y / c.w * 0.5f) * size.y);
    return std::abs(screen.x) < 8.0f * size.x && std::abs(screen.y) < 8.0f * size.y;
}

bool ScreenProjection::direction(glm::vec3 dir, glm::vec2& screen) const {
    // A point at infinity: w = 0 drops the camera's translation (eye is not needed for it).
    const glm::vec4 c = viewProj * glm::vec4(dir, 0.0f);
    if (c.w <= 1e-6f) return false;
    screen = glm::vec2((c.x / c.w * 0.5f + 0.5f) * size.x, (0.5f - c.y / c.w * 0.5f) * size.y);
    return std::abs(screen.x) < 8.0f * size.x && std::abs(screen.y) < 8.0f * size.y;
}

} // namespace voxel::ui
