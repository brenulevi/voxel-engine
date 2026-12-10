#include "FighterHud.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kDeg = kPi / 180.0f;

// --- Stroke font ---------------------------------------------------------------------------
// Glyphs on a 4 x 6 cell (x right, y down, the baseline at y = 6). Polylines are separated by '|';
// a point is either two digits ("41" = x 4, y 1) or "x,y" with decimals. '\x01' is alpha.
struct Glyph {
    char c;
    const char* strokes;
};
const Glyph kGlyphs[] = {
    {'0', "10 30 41 45 36 16 05 01 10"},
    {'1', "11 20 26|16 36"},
    {'2', "01 10 30 41 42 06 46"},
    {'3', "01 10 30 41 42 33 13|33 44 45 36 16 05"},
    {'4', "36 30 04 44"},
    {'5', "40 00 02 32 43 45 36 16 05"},
    {'6', "41 30 10 01 05 16 36 45 43 32 12 03"},
    {'7', "00 40 41 16"},
    {'8', "10 30 41 42 33 13 04 05 16 36 45 44 33|13 02 01 10"},
    {'9', "05 16 36 45 41 30 10 01 03 14 34 43"},
    {'A', "06 01 10 30 41 46|03 43"},
    {'B', "00 30 41 42 33 03|33 44 45 36 06 00"},
    {'C', "41 30 10 01 05 16 36 45"},
    {'D', "00 20 42 44 26 06 00"},
    {'E', "40 00 06 46|03 33"},
    {'F', "40 00 06|03 33"},
    {'G', "41 30 10 01 05 16 36 45 43 23"},
    {'H', "00 06|40 46|03 43"},
    {'I', "10 30|20 26|16 36"},
    {'J', "40 45 36 16 05"},
    {'K', "00 06|40 03 46"},
    {'L', "00 06 46"},
    {'M', "06 00 23 40 46"},
    {'N', "06 00 46 40"},
    {'O', "10 30 41 45 36 16 05 01 10"},
    {'P', "06 00 30 41 42 33 03"},
    {'Q', "10 30 41 45 36 16 05 01 10|24 46"},
    {'R', "06 00 30 41 42 33 03|23 46"},
    {'S', "41 30 10 01 02 13 33 44 45 36 16 05"},
    {'T', "00 40|20 26"},
    {'U', "00 05 16 36 45 40"},
    {'V', "00 26 40"},
    {'W', "00 16 23 36 40"},
    {'X', "00 46|40 06"},
    {'Y', "00 23 40|23 26"},
    {'Z', "00 40 06 46"},
    {'-', "0.6,3 3.4,3"},
    {'+', "0,3 4,3|2,1 2,5"},
    {'/', "06 40"},
    {':', "1.6,1.6 2.4,1.6|1.6,4.6 2.4,4.6"},
    {'%', "06 40|0,0 1,0 1,1 0,1 0,0|3,5 4,5 4,6 3,6 3,5"},
    {'.', "1.6,5.4 2.4,5.4 2.4,6 1.6,6 1.6,5.4"},
    {',', "2.4,5 1.6,7"},
    {'\x01', "4,2 2.6,4.6 1.8,5.6 1,5.6 0.2,4.6 0.2,3.4 1,2.4 1.8,2.4 2.6,3.4 4,6"},
};
constexpr float kAdvance = 5.6f; // cell units per character
bool narrow(char c) { return c == '.' || c == ',' || c == ':'; }
float advance(char c) { return narrow(c) ? 3.0f : kAdvance; }

// Parsed glyphs: polylines of points in cell units.
using Polyline = std::vector<ImVec2>;
const std::vector<Polyline>& glyphLines(char c) {
    static std::vector<std::vector<Polyline>> table = [] {
        std::vector<std::vector<Polyline>> t(128);
        for (const Glyph& g : kGlyphs) {
            std::vector<Polyline>& lines = t[size_t(uint8_t(g.c))];
            lines.emplace_back();
            const char* s = g.strokes;
            while (*s) {
                if (*s == ' ') { ++s; continue; }
                if (*s == '|') { lines.emplace_back(); ++s; continue; }
                const char* end = s;
                while (*end && *end != ' ' && *end != '|') ++end;
                const std::string tok(s, end);
                ImVec2 p;
                if (const size_t comma = tok.find(','); comma != std::string::npos) {
                    p = ImVec2(std::strtof(tok.c_str(), nullptr), std::strtof(tok.c_str() + comma + 1, nullptr));
                } else {
                    p = ImVec2(float(tok[0] - '0'), float(tok[1] - '0'));
                }
                lines.back().push_back(p);
                s = end;
            }
        }
        return t;
    }();
    static const std::vector<Polyline> none;
    if (c >= 'a' && c <= 'z') c = char(c - 32);
    const auto i = size_t(uint8_t(c));
    return i < table.size() ? table[i] : none;
}

ImVec2 operator+(ImVec2 a, ImVec2 b) { return {a.x + b.x, a.y + b.y}; }
ImVec2 operator-(ImVec2 a, ImVec2 b) { return {a.x - b.x, a.y - b.y}; }
ImVec2 operator*(ImVec2 a, float s) { return {a.x * s, a.y * s}; }
float length(ImVec2 a) { return std::sqrt(a.x * a.x + a.y * a.y); }
ImVec2 normalized(ImVec2 a) {
    const float l = length(a);
    return l > 1e-6f ? a * (1.0f / l) : ImVec2(1.0f, 0.0f);
}
ImVec2 perp(ImVec2 t) { return {-t.y, t.x}; } // (1,0) -> (0,1): right -> screen down

// Collects strokes, then draws them all twice: a dark outline pass, then the bright pass, so an
// outline never covers another symbol's bright line.
struct Pen {
    std::vector<std::pair<Polyline, bool>> strokes; // points, closed
    void line(ImVec2 a, ImVec2 b) { strokes.push_back({{a, b}, false}); }
    void poly(Polyline p, bool closed = false) {
        if (p.size() >= 2) strokes.push_back({std::move(p), closed});
    }
    void dashed(ImVec2 a, ImVec2 b, float dash, float gap) {
        const float len = length(b - a);
        const ImVec2 d = normalized(b - a);
        for (float s = 0.0f; s < len; s += dash + gap) line(a + d * s, a + d * std::min(s + dash, len));
    }
    void circle(ImVec2 c, float r, int segments = 24) {
        Polyline p;
        for (int i = 0; i < segments; ++i) {
            const float a = float(i) / float(segments) * 2.0f * kPi;
            p.push_back(c + ImVec2(std::cos(a), std::sin(a)) * r);
        }
        poly(std::move(p), true);
    }
    void rect(ImVec2 mn, ImVec2 mx) { poly({mn, {mx.x, mn.y}, mx, {mn.x, mx.y}}, true); }

    static float textWidth(const char* s, float h) {
        float w = 0.0f;
        for (int i = 0; s[i]; ++i) w += advance(s[i]);
        return w == 0.0f ? 0.0f : (w - (kAdvance - 4.0f)) * h / 6.0f;
    }
    // Text of cap height h. align: 0 left, 0.5 centered, 1 right (along the text direction); the
    // anchor is the vertical middle of the caps. angle rotates the text around the anchor.
    void text(ImVec2 anchor, const char* s, float h, float align = 0.0f, float angle = 0.0f) {
        const float k = h / 6.0f;
        const ImVec2 t(std::cos(angle), std::sin(angle)), n = perp(t);
        const float x0 = -textWidth(s, h) * align;
        float gx = x0;
        for (int i = 0; s[i]; gx += advance(s[i]) * k, ++i) {
            const float shift = narrow(s[i]) ? -1.2f : 0.0f; // narrow glyphs are drawn around x = 2
            for (const Polyline& gl : glyphLines(s[i])) {
                Polyline p;
                for (ImVec2 q : gl) p.push_back(anchor + t * (gx + (q.x + shift) * k) + n * ((q.y - 3.0f) * k));
                poly(std::move(p));
            }
        }
    }

    void flush(ImDrawList* dl, ImU32 col, float width, bool shadow) {
        if (shadow) {
            const ImU32 dark = IM_COL32(0, 0, 0, int(110 * ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255));
            for (auto& [p, closed] : strokes)
                dl->AddPolyline(p.data(), int(p.size()), dark, closed ? ImDrawFlags_Closed : 0, width + 2.5f);
        }
        for (auto& [p, closed] : strokes)
            dl->AddPolyline(p.data(), int(p.size()), col, closed ? ImDrawFlags_Closed : 0, width);
        strokes.clear();
    }
};

// Heading convention of the telemetry: 0 = -Z (north), clockwise, so 90 deg = +X (east).
glm::vec3 direction(float heading, float pitch) {
    return {std::sin(heading) * std::cos(pitch), std::sin(pitch), -std::cos(heading) * std::cos(pitch)};
}
float headingOf(glm::vec3 d) {
    float h = std::atan2(d.x, -d.z);
    return h < 0.0f ? h + 2.0f * kPi : h;
}
float wrapPi(float a) {
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

std::string withThousands(int v) {
    std::string digits = std::to_string(std::abs(v)), out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return v < 0 ? "-" + out : out;
}

// Speed of sound in the standard atmosphere (troposphere, then the constant-temperature layer).
float speedOfSound(float altitude) {
    const float temperature = std::max(288.15f - 0.0065f * altitude, 216.65f);
    return std::sqrt(1.4f * 287.05f * temperature);
}

} // namespace

void FighterHud::draw(ImDrawList* dl, const FighterHudInput& in) {
    if (!settings.enabled) return;
    const auto& t = in.telemetry;
    const float W = in.screen.x, H = in.screen.y;
    const float u = H * settings.scale / 1000.0f; // layout unit: a thousandth of the screen height
    const ImVec2 c(W * 0.5f, H * 0.5f);
    const bool flash = std::fmod(in.time, 0.5) < 0.3;
    Pen pen;

    // Directions at infinity, seen from the camera.
    auto project = [&](glm::vec3 dir, ImVec2& out) {
        const glm::vec4 clip = in.viewProj * glm::vec4(in.cameraPosition + dir * 10000.0f, 1.0f);
        if (clip.w <= 1e-3f) return false;
        out = ImVec2((clip.x / clip.w * 0.5f + 0.5f) * W, (0.5f - clip.y / clip.w * 0.5f) * H);
        return std::abs(out.x) < 4.0f * W && std::abs(out.y) < 4.0f * H;
    };

    // The conformal field: ladder and flight path marker stay inside it.
    const ImVec2 fieldMin(c.x - 270.0f * u, c.y - 350.0f * u), fieldMax(c.x + 270.0f * u, c.y + 225.0f * u);
    auto inField = [&](ImVec2 p, float margin = 0.0f) {
        return p.x > fieldMin.x - margin && p.x < fieldMax.x + margin && p.y > fieldMin.y - margin && p.y < fieldMax.y + margin;
    };

    // --- Flight path marker, pitch ladder ---------------------------------------------------
    const float speed = glm::length(t.velocity);
    const glm::vec3 nose = in.planeRotation * glm::vec3(0, 0, -1);
    const glm::vec3 path = speed > 2.0f ? t.velocity / speed : nose;
    const float pathHeading = headingOf(path);
    const float r = 11.0f * u; // flight path marker radius

    ImVec2 fpm;
    const bool fpmVisible = project(path, fpm);
    float pxPerDeg = 0.0f;
    {
        ImVec2 a, b;
        if (project(direction(pathHeading, 0.0f), a) && project(direction(pathHeading, kDeg), b)) pxPerDeg = length(b - a);
    }

    Pen ladder; // clipped to the field
    if (settings.ladder) {
        for (int deg = -85; deg <= 85; deg += 5) {
            const float th = float(deg) * kDeg;
            ImVec2 C, C2, Ch;
            if (!project(direction(pathHeading, th), C) || !inField(C, 200.0f * u)) continue;
            if (!project(direction(pathHeading + 0.01f, th), C2)) continue;
            const ImVec2 tan = normalized(C2 - C);
            // Unit vector towards the horizon (the ticks point there; negative rungs bend there).
            ImVec2 toHorizon = perp(tan);
            if (deg != 0 && project(direction(pathHeading, th - (deg > 0 ? 1.0f : -1.0f) * kDeg), Ch))
                toHorizon = normalized(Ch - C);
            if (deg == 0) {
                const float half = 250.0f * u, gap = 45.0f * u;
                ladder.line(C - tan * half, C - tan * gap);
                ladder.line(C + tan * gap, C + tan * half);
                continue;
            }
            const float half = 105.0f * u, gap = 42.0f * u, tick = 16.0f * u;
            char label[8];
            std::snprintf(label, sizeof(label), "%d", deg);
            for (float side : {-1.0f, 1.0f}) {
                const ImVec2 inner = C + tan * (side * gap);
                ImVec2 outer = C + tan * (side * half);
                if (deg < 0) {
                    // Rungs below the horizon are dashed and their outer ends bend towards the
                    // horizon by half the pitch angle, so a dive reads at a glance.
                    outer = outer + toHorizon * ((half - gap) * std::tan(std::abs(th) * 0.5f));
                    ladder.dashed(inner, outer, 13.0f * u, 8.0f * u);
                } else {
                    ladder.line(inner, outer);
                }
                ladder.line(inner, inner + toHorizon * tick);
                // Numbers beyond the outer ends, upright with the rung (never upside down).
                ImVec2 along = normalized(outer - inner);
                ImVec2 reading = along.x >= 0.0f ? along : along * -1.0f;
                const bool after = (along.x >= 0.0f);
                ladder.text(outer + along * (8.0f * u), label, 14.0f * u, after ? 0.0f : 1.0f, std::atan2(reading.y, reading.x));
            }
        }
    }

    // Flight path marker: where the airplane is actually going. Held at the field's edge (with an
    // X through it) when the path is outside it.
    if (fpmVisible || speed > 2.0f) {
        ImVec2 p = fpm;
        bool limited = !fpmVisible || !inField(p);
        if (limited) {
            if (!fpmVisible) p = c + ImVec2(0.0f, 1.0f) * (fieldMax.y - c.y);
            p.x = std::clamp(p.x, fieldMin.x + 3.0f * r, fieldMax.x - 3.0f * r);
            p.y = std::clamp(p.y, fieldMin.y + 2.0f * r, fieldMax.y - r);
        }
        pen.circle(p, r, 20);
        pen.line(p + ImVec2(-r, 0), p + ImVec2(-2.6f * r, 0));
        pen.line(p + ImVec2(r, 0), p + ImVec2(2.6f * r, 0));
        pen.line(p + ImVec2(0, -r), p + ImVec2(0, -1.9f * r));
        if (limited) {
            pen.line(p + ImVec2(-0.7f, -0.7f) * r, p + ImVec2(0.7f, 0.7f) * r);
            pen.line(p + ImVec2(-0.7f, 0.7f) * r, p + ImVec2(0.7f, -0.7f) * r);
        }
        // Approach bracket with the flaps down: the airplane is at the best approach angle of
        // attack when the marker sits in the middle (marker low in the bracket = slow).
        if (in.surfaces.flaps > 0.25f && pxPerDeg > 0.0f && !limited) {
            constexpr float kApproachAoA = 8.0f; // deg; the trainer stalls near 15
            const float x = p.x - 3.4f * r;
            const float mid = p.y - (glm::degrees(t.angleOfAttack) - kApproachAoA) * pxPerDeg;
            const float half = std::max(1.0f * pxPerDeg, 1.6f * r);
            pen.poly({{x + 0.6f * r, mid - half}, {x, mid - half}, {x, mid + half}, {x + 0.6f * r, mid + half}});
            pen.line({x, mid}, {x + 0.6f * r, mid});
        }
    }

    // Nose cross: where the nose points (mouse aim turns it onto the aim circle). It turns with the
    // airplane's bank as seen on screen, and flashes in a stall.
    ImVec2 wl;
    const bool wlVisible = project(nose, wl);
    if (wlVisible && (!t.stalled || flash)) {
        ImVec2 side;
        const glm::vec3 right = in.planeRotation * glm::vec3(1, 0, 0);
        ImVec2 tan(1.0f, 0.0f);
        if (project(glm::normalize(nose + right * 0.01f), side)) tan = normalized(side - wl);
        const ImVec2 dn = perp(tan);
        const float in0 = 4.0f * u, out0 = 14.0f * u;
        pen.line(wl - tan * out0, wl - tan * in0);
        pen.line(wl + tan * in0, wl + tan * out0);
        pen.line(wl - dn * (0.7f * out0), wl - dn * in0);
        pen.line(wl + dn * in0, wl + dn * (0.7f * out0));
    }

    // Mouse aim: the circle the airplane is told to fly to, dotted to the nose when they're apart.
    ImVec2 aimPt;
    if (in.aim && project(*in.aim, aimPt)) {
        const float ar = 15.0f * u;
        pen.circle(aimPt, ar, 28);
        pen.circle(aimPt, 1.2f * u + 0.6f, 6);
        if (wlVisible) {
            const ImVec2 d = wl - aimPt;
            const float len = length(d);
            const float from = ar + 8.0f * u, to = len - 32.0f * u;
            const ImVec2 dir = normalized(d);
            for (float s = from; s < to; s += 14.0f * u) pen.line(aimPt + dir * s, aimPt + dir * std::min(s + 4.0f * u, to));
        }
    }

    // --- Heading tape (top) -------------------------------------------------------------------
    {
        const float y0 = c.y - 395.0f * u, halfWidth = 150.0f * u, pxDeg = halfWidth / 15.0f;
        const float hdg = glm::degrees(t.heading);
        const int first = int(std::floor(hdg - 15.0f)) / 5 * 5 - 5;
        for (int d = first; d <= int(hdg + 16.0f); d += 5) {
            const float x = c.x + (float(d) - hdg) * pxDeg;
            if (std::abs(x - c.x) > halfWidth + 0.5f) continue;
            const int dn = ((d % 360) + 360) % 360;
            const bool major = dn % 10 == 0;
            pen.line({x, y0}, {x, y0 - (major ? 14.0f : 7.0f) * u});
            if (major) {
                char s[4];
                std::snprintf(s, sizeof(s), "%02d", dn / 10);
                pen.text({x, y0 - 30.0f * u}, s, 15.0f * u, 0.5f);
            }
        }
        // Caret and the heading under it.
        pen.poly({{c.x - 7.0f * u, y0 + 13.0f * u}, {c.x, y0 + 4.0f * u}, {c.x + 7.0f * u, y0 + 13.0f * u}});
        char s[8];
        std::snprintf(s, sizeof(s), "%03d", int(std::lround(hdg)) % 360);
        pen.text({c.x, y0 + 30.0f * u}, s, 16.0f * u, 0.5f);
        // Aim heading bug: a hollow diamond on the tape, held at the end when off the tape.
        if (in.aim && glm::length(glm::vec2(in.aim->x, in.aim->z)) > 0.05f) {
            const float delta = glm::degrees(wrapPi(headingOf(*in.aim) - t.heading));
            const float x = c.x + std::clamp(delta, -15.0f, 15.0f) * pxDeg, y = y0 + 9.0f * u, k = 6.0f * u;
            if (std::abs(delta) > 1.0f) pen.poly({{x, y - k}, {x + k, y}, {x, y + k}, {x - k, y}}, true);
        }
    }

    // --- Airspeed (left) and altitude (right) ---------------------------------------------------
    const float boxY = c.y - 40.0f * u, boxW = 96.0f * u, boxH = 36.0f * u, colX = 330.0f * u;
    const float big = 20.0f * u, small = 15.0f * u, row = 30.0f * u;
    char s[32];
    {
        const ImVec2 b(c.x - colX, boxY);
        pen.rect(b - ImVec2(boxW, boxH) * 0.5f, b + ImVec2(boxW, boxH) * 0.5f);
        std::snprintf(s, sizeof(s), "%d", int(std::lround(t.airspeed * 1.94384f)));
        pen.text(b + ImVec2(boxW * 0.5f - 8.0f * u, 0.0f), s, big, 1.0f);
        const float x = b.x - boxW * 0.5f;
        float y = b.y + boxH * 0.5f + row;
        std::snprintf(s, sizeof(s), "\x01 %.1f", glm::degrees(t.angleOfAttack));
        pen.text({x, y}, s, small);
        y += row;
        std::snprintf(s, sizeof(s), "M %.2f", t.airspeed / speedOfSound(t.altitude));
        pen.text({x, y}, s, small);
        y += row;
        std::snprintf(s, sizeof(s), "G %.1f", t.gLoad);
        pen.text({x, y}, s, small);
    }
    {
        const ImVec2 b(c.x + colX, boxY);
        pen.rect(b - ImVec2(boxW, boxH) * 0.5f, b + ImVec2(boxW, boxH) * 0.5f);
        // Altitude in feet, the last two digits rounded to 10 ft like a real readout.
        const int ft = int(std::lround(t.altitude * 3.28084f / 10.0f)) * 10;
        pen.text(b + ImVec2(boxW * 0.5f - 8.0f * u, 0.0f), withThousands(ft).c_str(), big, 1.0f);
        const float x = b.x - boxW * 0.5f;
        float y = b.y + boxH * 0.5f + row;
        // Radar (above-ground) altitude when low.
        const float agl = t.heightAboveGround * 3.28084f;
        if (agl < 5000.0f) {
            pen.text({x, y}, ("R " + withThousands(int(std::lround(agl / 10.0f)) * 10)).c_str(), small);
        }
        y += row;
        std::snprintf(s, sizeof(s), "VV %+d", int(std::lround(t.verticalSpeed * 196.85f / 10.0f)) * 10);
        pen.text({x, y}, s, small);
        y += row;
        std::snprintf(s, sizeof(s), "GS %d", int(std::lround(t.groundSpeed * 1.94384f)));
        pen.text({x, y}, s, small);
        // Damage, under the altitude column.
        if (t.engineHealth < 0.999f) {
            y += row * 1.4f;
            std::snprintf(s, sizeof(s), "ENG %d%%", int(t.engineHealth * 100.0f));
            pen.text({x, y}, s, small);
        }
        if (t.wingHealth < 0.999f) {
            y += row;
            std::snprintf(s, sizeof(s), "WING %d%%", int(t.wingHealth * 100.0f));
            pen.text({x, y}, s, small);
        }
    }

    // --- Lower left: mode and configuration ----------------------------------------------------
    {
        const float x = c.x - colX - boxW * 0.5f;
        float y = c.y + 200.0f * u;
        pen.text({x, y}, in.autopilot ? "AUTO" : (in.aim ? "AIM" : "MAN"), small);
        y += row;
        std::snprintf(s, sizeof(s), "THR %d", int(std::lround(in.surfaces.throttle * 100.0f)));
        pen.text({x, y}, s, small);
        y += row;
        const float f = in.surfaces.flaps;
        pen.text({x, y}, f < 0.25f ? "FLAP UP" : f < 0.75f ? "FLAP 1/2" : "FLAP FULL", small);
        if (in.surfaces.brakes) {
            y += row;
            pen.text({x, y}, "BRK", small);
        }
        if (t.wheelsOnGround > 0) {
            y += row;
            pen.text({x, y}, "WOW", small);
        }
    }

    // --- Bank scale (bottom) --------------------------------------------------------------------
    {
        const ImVec2 o(c.x, c.y + 262.0f * u);
        const float R = 95.0f * u;
        for (int a : {-60, -45, -30, -20, -10, 0, 10, 20, 30, 45, 60}) {
            const float ar = float(a) * kDeg;
            const ImVec2 d(std::sin(ar), std::cos(ar));
            const float len = (a == 0 || std::abs(a) == 30 || std::abs(a) == 60) ? 12.0f * u : 7.0f * u;
            pen.line(o + d * R, o + d * (R + len));
        }
        // The pointer follows the airplane's floor: right bank swings it left, like the model.
        const float b = std::clamp(t.bank, -75.0f * kDeg, 75.0f * kDeg);
        const ImVec2 d(-std::sin(b), std::cos(b)), tn = perp(d);
        const ImVec2 tip = o + d * (R - 2.0f * u);
        pen.poly({tip, tip - d * (11.0f * u) + tn * (6.0f * u), tip - d * (11.0f * u) - tn * (6.0f * u)}, true);
    }

    // --- Warnings ---------------------------------------------------------------------------
    {
        const char* warning = nullptr;
        const float timeToImpact = t.verticalSpeed < -1.0f ? t.heightAboveGround / -t.verticalSpeed : 1e9f;
        if (t.wheelsOnGround == 0 && timeToImpact < 6.0f && t.heightAboveGround < 300.0f) warning = "PULL UP";
        else if (t.stalled && t.wheelsOnGround == 0) warning = "STALL";
        if (warning && flash) {
            const ImVec2 p(c.x, c.y - 300.0f * u);
            const float h = 24.0f * u, w = Pen::textWidth(warning, h);
            pen.text(p, warning, h, 0.5f);
            pen.rect(p - ImVec2(w * 0.5f + 12.0f * u, h * 0.5f + 10.0f * u), p + ImVec2(w * 0.5f + 12.0f * u, h * 0.5f + 10.0f * u));
        }
    }

    // --- Draw -----------------------------------------------------------------------------------
    const glm::vec3 col = glm::clamp(settings.color, 0.0f, 1.0f);
    const ImU32 color = IM_COL32(int(col.r * 255), int(col.g * 255), int(col.b * 255), int(settings.brightness * 255));
    const float width = std::max(1.2f, 1.9f * u);
    dl->PushClipRect(fieldMin, fieldMax, true);
    ladder.flush(dl, color, width, settings.shadow);
    dl->PopClipRect();
    pen.flush(dl, color, width, settings.shadow);
}

void FighterHud::settingsUi() {
    ImGui::Checkbox("Head-up display", &settings.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Pitch ladder", &settings.ladder);
    ImGui::SameLine();
    ImGui::Checkbox("Outline", &settings.shadow);
    ImGui::ColorEdit3("HUD color", &settings.color.x, ImGuiColorEditFlags_NoInputs);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::SliderFloat("Brightness", &settings.brightness, 0.2f, 1.0f, "%.2f");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::SliderFloat("HUD size", &settings.scale, 0.6f, 1.6f, "%.2f");
}
