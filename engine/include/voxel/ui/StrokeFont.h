#pragma once
#include <glm/glm.hpp>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace voxel::ui {

// A vector font made of line strokes, for head-up displays, gauges and other symbology that must
// stay sharp at any size and angle (no textures, no font files).
//
// Glyphs are drawn on a cell 4 units wide and 6 tall: x to the right, y down, the top of the caps
// at y = 0 and the baseline at y = 6 (descenders may go below). Text is UTF-8; lowercase letters
// are drawn as capitals.
class StrokeFont {
public:
    using Polyline = std::vector<glm::vec2>;
    struct Glyph {
        std::vector<Polyline> strokes;
        float advance = kAdvance; // cell units to the next glyph
        float offsetX = 0.0f;     // shifts the strokes (narrow glyphs drawn around x = 2)
    };
    static constexpr float kCellWidth = 4.0f, kCellHeight = 6.0f, kAdvance = 5.6f;

    // The built-in font: A-Z, 0-9, common punctuation, and a few symbols for instruments:
    // degree sign, alpha, beta, delta.
    static const StrokeFont& standard();

    // Adds or replaces a glyph. Strokes are polylines separated by '|'; each point is two digits
    // ("41" = x 4, y 1) or "x,y" with decimals, separated by spaces. For example a plus sign:
    // "0,3 4,3|2,1 2,5". Glyph data is parsed once here, not when text is drawn.
    void setGlyph(char32_t codepoint, std::string_view strokes, float advance = kAdvance, float offsetX = 0.0f);
    const Glyph* glyph(char32_t codepoint) const; // null when the font has none (drawn as a gap)

    // Width of a line of text with caps capHeight tall, in the same units as capHeight.
    float textWidth(std::string_view utf8, float capHeight) const;

    // Lays text out as polylines. anchor is the vertical middle of the caps; align is 0 for left,
    // 0.5 for centered, 1 for right (along the text direction); angle (radians) turns the text
    // around the anchor. y grows down, as on screen. Each polyline is passed to out.
    void layout(std::string_view utf8, glm::vec2 anchor, float capHeight, float align, float angle,
                const std::function<void(Polyline&&)>& out) const;

    // Next codepoint of a UTF-8 string (invalid bytes come out as U+FFFD).
    static char32_t nextCodepoint(std::string_view s, size_t& i);

private:
    std::unordered_map<char32_t, Glyph> m_glyphs;
};

} // namespace voxel::ui
