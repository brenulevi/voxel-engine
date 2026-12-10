#include "voxel/ui/StrokeFont.h"
#include <cmath>
#include <cstdlib>
#include <string>

namespace voxel::ui {

namespace {

struct GlyphDef {
    char32_t c;
    const char* strokes;
    bool narrow = false; // punctuation drawn around x = 2, with a short advance
};

// Cell: 4 wide, 6 tall, y down. "41" = (4, 1); "2.4,5" = (2.4, 5).
const GlyphDef kStandard[] = {
    {U'0', "10 30 41 45 36 16 05 01 10"},
    {U'1', "11 20 26|16 36"},
    {U'2', "01 10 30 41 42 06 46"},
    {U'3', "01 10 30 41 42 33 13|33 44 45 36 16 05"},
    {U'4', "36 30 04 44"},
    {U'5', "40 00 02 32 43 45 36 16 05"},
    {U'6', "41 30 10 01 05 16 36 45 43 32 12 03"},
    {U'7', "00 40 41 16"},
    {U'8', "10 30 41 42 33 13 04 05 16 36 45 44 33|13 02 01 10"},
    {U'9', "05 16 36 45 41 30 10 01 03 14 34 43"},
    {U'A', "06 01 10 30 41 46|03 43"},
    {U'B', "00 30 41 42 33 03|33 44 45 36 06 00"},
    {U'C', "41 30 10 01 05 16 36 45"},
    {U'D', "00 20 42 44 26 06 00"},
    {U'E', "40 00 06 46|03 33"},
    {U'F', "40 00 06|03 33"},
    {U'G', "41 30 10 01 05 16 36 45 43 23"},
    {U'H', "00 06|40 46|03 43"},
    {U'I', "10 30|20 26|16 36"},
    {U'J', "40 45 36 16 05"},
    {U'K', "00 06|40 03 46"},
    {U'L', "00 06 46"},
    {U'M', "06 00 23 40 46"},
    {U'N', "06 00 46 40"},
    {U'O', "10 30 41 45 36 16 05 01 10"},
    {U'P', "06 00 30 41 42 33 03"},
    {U'Q', "10 30 41 45 36 16 05 01 10|24 46"},
    {U'R', "06 00 30 41 42 33 03|23 46"},
    {U'S', "41 30 10 01 02 13 33 44 45 36 16 05"},
    {U'T', "00 40|20 26"},
    {U'U', "00 05 16 36 45 40"},
    {U'V', "00 26 40"},
    {U'W', "00 16 23 36 40"},
    {U'X', "00 46|40 06"},
    {U'Y', "00 23 40|23 26"},
    {U'Z', "00 40 06 46"},
    {U'-', "0.6,3 3.4,3"},
    {U'+', "0,3 4,3|2,1 2,5"},
    {U'=', "0,2 4,2|0,4 4,4"},
    {U'*', "2,1 2,5|0.3,2 3.7,4|0.3,4 3.7,2"},
    {U'/', "06 40"},
    {U'\\', "00 46"},
    {U'<', "40 03 46"},
    {U'>', "00 43 06"},
    {U'(', "3,0 2,1 1.6,3 2,5 3,6"},
    {U')', "1,0 2,1 2.4,3 2,5 1,6"},
    {U'[', "30 10 16 36"},
    {U']', "10 30 36 16"},
    {U'#', "1,0 1,6|3,0 3,6|0,2 4,2|0,4 4,4"},
    {U'%', "06 40|0,0 1,0 1,1 0,1 0,0|3,5 4,5 4,6 3,6 3,5"},
    {U'?', "01 10 30 41 42 2,3.2 2,4.2|2,5.6 2,6"},
    {U'_', "0,6.6 4,6.6"},
    {U'"', "1,0 1,1.4|3,0 3,1.4"},
    {U'.', "1.6,5.4 2.4,5.4 2.4,6 1.6,6 1.6,5.4", true},
    {U',', "2.4,5 1.6,7", true},
    {U':', "1.6,1.6 2.4,1.6|1.6,4.6 2.4,4.6", true},
    {U'!', "2,0 2,4.2|2,5.6 2,6", true},
    {U'\'', "2,0 2,1.4", true},
    {U'°', "1.2,0 2.8,0 3.4,0.6 3.4,1.6 2.8,2.2 1.2,2.2 0.6,1.6 0.6,0.6 1.2,0"}, // degree
    {U'α', "4,2 2.6,4.6 1.8,5.6 1,5.6 0.2,4.6 0.2,3.4 1,2.4 1.8,2.4 2.6,3.4 4,6"}, // alpha
    {U'β', "0,7.5 0,1 1,0 2.6,0 3.4,0.8 3.4,1.8 2.4,2.8 1,2.8|2.4,2.8 3.6,3.8 3.6,5 2.6,6 1,6 0,5"}, // beta
    {U'Δ', "06 20 46 06"}, // delta
};

} // namespace

const StrokeFont& StrokeFont::standard() {
    static const StrokeFont font = [] {
        StrokeFont f;
        for (const GlyphDef& g : kStandard) f.setGlyph(g.c, g.strokes, g.narrow ? 3.0f : kAdvance, g.narrow ? -1.2f : 0.0f);
        f.setGlyph(U' ', "");
        return f;
    }();
    return font;
}

void StrokeFont::setGlyph(char32_t codepoint, std::string_view strokes, float advance, float offsetX) {
    Glyph g;
    g.advance = advance;
    g.offsetX = offsetX;
    Polyline current;
    size_t i = 0;
    auto endLine = [&] {
        if (current.size() >= 2) g.strokes.push_back(std::move(current));
        current.clear();
    };
    while (i < strokes.size()) {
        const char ch = strokes[i];
        if (ch == ' ') { ++i; continue; }
        if (ch == '|') { endLine(); ++i; continue; }
        size_t end = i;
        while (end < strokes.size() && strokes[end] != ' ' && strokes[end] != '|') ++end;
        const std::string tok(strokes.substr(i, end - i));
        if (const size_t comma = tok.find(','); comma != std::string::npos) {
            current.emplace_back(std::strtof(tok.c_str(), nullptr), std::strtof(tok.c_str() + comma + 1, nullptr));
        } else if (tok.size() == 2) {
            current.emplace_back(float(tok[0] - '0'), float(tok[1] - '0'));
        }
        i = end;
    }
    endLine();
    m_glyphs[codepoint] = std::move(g);
}

const StrokeFont::Glyph* StrokeFont::glyph(char32_t c) const {
    if (c >= U'a' && c <= U'z') c -= U'a' - U'A';
    const auto it = m_glyphs.find(c);
    return it == m_glyphs.end() ? nullptr : &it->second;
}

char32_t StrokeFont::nextCodepoint(std::string_view s, size_t& i) {
    const auto b = [&](size_t k) { return uint8_t(s[k]); };
    const uint8_t c = b(i);
    const int extra = c < 0x80 ? 0 : (c >> 5) == 0x6 ? 1 : (c >> 4) == 0xE ? 2 : (c >> 3) == 0x1E ? 3 : -1;
    if (extra == 0) return char32_t(s[i++] & 0x7F);
    if (extra < 0 || i + size_t(extra) >= s.size()) {
        ++i;
        return U'\uFFFD';
    }
    char32_t cp = extra == 0 ? c : extra == 1 ? (c & 0x1F) : extra == 2 ? (c & 0x0F) : (c & 0x07);
    for (int k = 1; k <= extra; ++k) {
        if ((b(i + size_t(k)) & 0xC0) != 0x80) {
            ++i;
            return U'�';
        }
        cp = (cp << 6) | (b(i + size_t(k)) & 0x3F);
    }
    i += size_t(extra) + 1;
    return cp;
}

float StrokeFont::textWidth(std::string_view utf8, float capHeight) const {
    float w = 0.0f;
    for (size_t i = 0; i < utf8.size();) {
        const Glyph* g = glyph(nextCodepoint(utf8, i));
        w += g ? g->advance : kAdvance;
    }
    return w == 0.0f ? 0.0f : (w - (kAdvance - kCellWidth)) * capHeight / kCellHeight;
}

void StrokeFont::layout(std::string_view utf8, glm::vec2 anchor, float capHeight, float align, float angle,
                        const std::function<void(Polyline&&)>& out) const {
    const float k = capHeight / kCellHeight;
    const glm::vec2 t(std::cos(angle), std::sin(angle)), n(-t.y, t.x); // along the text, and down
    float x = -textWidth(utf8, capHeight) * align;
    for (size_t i = 0; i < utf8.size();) {
        const Glyph* g = glyph(nextCodepoint(utf8, i));
        if (!g) {
            x += kAdvance * k;
            continue;
        }
        for (const Polyline& stroke : g->strokes) {
            Polyline p;
            p.reserve(stroke.size());
            for (glm::vec2 q : stroke) p.push_back(anchor + t * (x + (q.x + g->offsetX) * k) + n * ((q.y - kCellHeight * 0.5f) * k));
            out(std::move(p));
        }
        x += g->advance * k;
    }
}

} // namespace voxel::ui
