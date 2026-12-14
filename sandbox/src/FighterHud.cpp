#include "FighterHud.h"
#include "voxel/ui/VectorCanvas.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kDeg = kPi / 180.0f;

glm::vec2 normalized(glm::vec2 a) {
    const float l = glm::length(a);
    return l > 1e-6f ? a / l : glm::vec2(1.0f, 0.0f);
}
glm::vec2 perp(glm::vec2 t) { return {-t.y, t.x}; } // (1,0) -> (0,1): right -> screen down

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
    const glm::vec2 c(W * 0.5f, H * 0.5f);
    const bool flash = std::fmod(in.time, 0.5) < 0.3;
    voxel::ui::VectorCanvas hud;
    const glm::vec3 col = glm::clamp(settings.color, 0.0f, 1.0f);
    hud.setColor(glm::vec4(col, settings.brightness));
    hud.setWidth(std::max(1.2f, 1.9f * u));
    hud.outline.enabled = settings.shadow;

    // Directions at infinity, seen from the camera.
    const voxel::ui::ScreenProjection projection{in.viewProj, in.screen};
    auto project = [&](glm::vec3 dir, glm::vec2& out) { return projection.direction(dir, out); };

    // The conformal field: ladder and flight path marker stay inside it.
    const glm::vec2 fieldMin(c.x - 270.0f * u, c.y - 350.0f * u), fieldMax(c.x + 270.0f * u, c.y + 225.0f * u);
    auto inField = [&](glm::vec2 p, float margin = 0.0f) {
        return p.x > fieldMin.x - margin && p.x < fieldMax.x + margin && p.y > fieldMin.y - margin && p.y < fieldMax.y + margin;
    };

    // --- Flight path marker, pitch ladder ---------------------------------------------------
    const float speed = glm::length(t.velocity);
    const glm::vec3 nose = in.planeRotation * glm::vec3(0, 0, -1);
    const glm::vec3 path = speed > 2.0f ? t.velocity / speed : nose;
    const float pathHeading = headingOf(path);
    const float r = 11.0f * u; // flight path marker radius

    glm::vec2 fpm;
    const bool fpmVisible = project(path, fpm);
    float pxPerDeg = 0.0f;
    {
        glm::vec2 a, b;
        if (project(direction(pathHeading, 0.0f), a) && project(direction(pathHeading, kDeg), b)) pxPerDeg = glm::length(b - a);
    }

    hud.pushClip(fieldMin, fieldMax); // the ladder stays in the field
    if (settings.ladder) {
        for (int deg = -85; deg <= 85; deg += 5) {
            const float th = float(deg) * kDeg;
            glm::vec2 C, C2, Ch;
            if (!project(direction(pathHeading, th), C) || !inField(C, 200.0f * u)) continue;
            if (!project(direction(pathHeading + 0.01f, th), C2)) continue;
            const glm::vec2 tan = normalized(C2 - C);
            // Unit vector towards the horizon (the ticks point there; negative rungs bend there).
            glm::vec2 toHorizon = perp(tan);
            if (deg != 0 && project(direction(pathHeading, th - (deg > 0 ? 1.0f : -1.0f) * kDeg), Ch))
                toHorizon = normalized(Ch - C);
            if (deg == 0) {
                const float half = 250.0f * u, gap = 45.0f * u;
                hud.line(C - tan * half, C - tan * gap);
                hud.line(C + tan * gap, C + tan * half);
                continue;
            }
            const float half = 105.0f * u, gap = 42.0f * u, tick = 16.0f * u;
            char label[8];
            std::snprintf(label, sizeof(label), "%d", deg);
            for (float side : {-1.0f, 1.0f}) {
                const glm::vec2 inner = C + tan * (side * gap);
                glm::vec2 outer = C + tan * (side * half);
                if (deg < 0) {
                    // Rungs below the horizon are dashed and their outer ends bend towards the
                    // horizon by half the pitch angle, so a dive reads at a glance.
                    outer = outer + toHorizon * ((half - gap) * std::tan(std::abs(th) * 0.5f));
                    hud.dashedLine(inner, outer, 13.0f * u, 8.0f * u);
                } else {
                    hud.line(inner, outer);
                }
                hud.line(inner, inner + toHorizon * tick);
                // Numbers beyond the outer ends, upright with the rung (never upside down).
                glm::vec2 along = normalized(outer - inner);
                glm::vec2 reading = along.x >= 0.0f ? along : along * -1.0f;
                const bool after = (along.x >= 0.0f);
                hud.text(outer + along * (8.0f * u), label, 14.0f * u, after ? 0.0f : 1.0f, std::atan2(reading.y, reading.x));
            }
        }
    }

    hud.popClip();

    // Flight path marker: where the airplane is actually going. Held at the field's edge (with an
    // X through it) when the path is outside it.
    if (fpmVisible || speed > 2.0f) {
        glm::vec2 p = fpm;
        bool limited = !fpmVisible || !inField(p);
        if (limited) {
            if (!fpmVisible) p = c + glm::vec2(0.0f, 1.0f) * (fieldMax.y - c.y);
            p.x = std::clamp(p.x, fieldMin.x + 3.0f * r, fieldMax.x - 3.0f * r);
            p.y = std::clamp(p.y, fieldMin.y + 2.0f * r, fieldMax.y - r);
        }
        hud.circle(p, r, 20);
        hud.line(p + glm::vec2(-r, 0), p + glm::vec2(-2.6f * r, 0));
        hud.line(p + glm::vec2(r, 0), p + glm::vec2(2.6f * r, 0));
        hud.line(p + glm::vec2(0, -r), p + glm::vec2(0, -1.9f * r));
        if (limited) {
            hud.line(p + glm::vec2(-0.7f, -0.7f) * r, p + glm::vec2(0.7f, 0.7f) * r);
            hud.line(p + glm::vec2(-0.7f, 0.7f) * r, p + glm::vec2(0.7f, -0.7f) * r);
        }
        // Approach bracket with the flaps down: the airplane is at the best approach angle of
        // attack when the marker sits in the middle (marker low in the bracket = slow).
        if (in.surfaces.flaps > 0.25f && pxPerDeg > 0.0f && !limited) {
            constexpr float kApproachAoA = 8.0f; // deg; the trainer stalls near 15
            const float x = p.x - 3.4f * r;
            const float mid = p.y - (glm::degrees(t.angleOfAttack) - kApproachAoA) * pxPerDeg;
            const float half = std::max(1.0f * pxPerDeg, 1.6f * r);
            hud.polyline({{x + 0.6f * r, mid - half}, {x, mid - half}, {x, mid + half}, {x + 0.6f * r, mid + half}});
            hud.line({x, mid}, {x + 0.6f * r, mid});
        }
    }

    // Nose cross: where the nose points (mouse aim turns it onto the aim circle). It turns with the
    // airplane's bank as seen on screen, and flashes in a stall.
    glm::vec2 wl;
    const bool wlVisible = project(nose, wl);
    if (wlVisible && (!t.stalled || flash)) {
        glm::vec2 side;
        const glm::vec3 right = in.planeRotation * glm::vec3(1, 0, 0);
        glm::vec2 tan(1.0f, 0.0f);
        if (project(glm::normalize(nose + right * 0.01f), side)) tan = normalized(side - wl);
        const glm::vec2 dn = perp(tan);
        const float in0 = 4.0f * u, out0 = 14.0f * u;
        hud.line(wl - tan * out0, wl - tan * in0);
        hud.line(wl + tan * in0, wl + tan * out0);
        hud.line(wl - dn * (0.7f * out0), wl - dn * in0);
        hud.line(wl + dn * in0, wl + dn * (0.7f * out0));
    }

    // Mouse aim: the circle the airplane is told to fly to, dotted to the nose when they're apart.
    glm::vec2 aimPt;
    if (in.aim && project(*in.aim, aimPt)) {
        const float ar = 15.0f * u;
        hud.circle(aimPt, ar, 28);
        hud.circle(aimPt, 1.2f * u + 0.6f, 6);
        if (wlVisible) {
            const glm::vec2 d = wl - aimPt;
            const float len = glm::length(d);
            const float from = ar + 8.0f * u, to = len - 32.0f * u;
            const glm::vec2 dir = normalized(d);
            for (float s = from; s < to; s += 14.0f * u) hud.line(aimPt + dir * s, aimPt + dir * std::min(s + 4.0f * u, to));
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
            hud.line({x, y0}, {x, y0 - (major ? 14.0f : 7.0f) * u});
            if (major) {
                char s[4];
                std::snprintf(s, sizeof(s), "%02d", dn / 10);
                hud.text({x, y0 - 30.0f * u}, s, 15.0f * u, 0.5f);
            }
        }
        // Caret and the heading under it.
        hud.polyline({{c.x - 7.0f * u, y0 + 13.0f * u}, {c.x, y0 + 4.0f * u}, {c.x + 7.0f * u, y0 + 13.0f * u}});
        char s[8];
        std::snprintf(s, sizeof(s), "%03d", int(std::lround(hdg)) % 360);
        hud.text({c.x, y0 + 30.0f * u}, s, 16.0f * u, 0.5f);
        // Aim heading bug: a hollow diamond on the tape, held at the end when off the tape.
        if (in.aim && glm::length(glm::vec2(in.aim->x, in.aim->z)) > 0.05f) {
            const float delta = glm::degrees(wrapPi(headingOf(*in.aim) - t.heading));
            const float x = c.x + std::clamp(delta, -15.0f, 15.0f) * pxDeg, y = y0 + 9.0f * u, k = 6.0f * u;
            if (std::abs(delta) > 1.0f) hud.polyline({{x, y - k}, {x + k, y}, {x, y + k}, {x - k, y}}, true);
        }
    }

    // --- Airspeed (left) and altitude (right) ---------------------------------------------------
    const float boxY = c.y - 40.0f * u, boxW = 96.0f * u, boxH = 36.0f * u, colX = 330.0f * u;
    const float big = 20.0f * u, small = 15.0f * u, row = 30.0f * u;
    char s[32];
    {
        const glm::vec2 b(c.x - colX, boxY);
        hud.rect(b - glm::vec2(boxW, boxH) * 0.5f, b + glm::vec2(boxW, boxH) * 0.5f);
        std::snprintf(s, sizeof(s), "%d", int(std::lround(t.airspeed * 1.94384f)));
        hud.text(b + glm::vec2(boxW * 0.5f - 8.0f * u, 0.0f), s, big, 1.0f);
        const float x = b.x - boxW * 0.5f;
        float y = b.y + boxH * 0.5f + row;
        std::snprintf(s, sizeof(s), "\xCE\xB1 %.1f", glm::degrees(t.angleOfAttack));
        hud.text({x, y}, s, small);
        y += row;
        std::snprintf(s, sizeof(s), "M %.2f", t.airspeed / speedOfSound(t.altitude));
        hud.text({x, y}, s, small);
        y += row;
        std::snprintf(s, sizeof(s), "G %.1f", t.gLoad);
        hud.text({x, y}, s, small);
    }
    {
        const glm::vec2 b(c.x + colX, boxY);
        hud.rect(b - glm::vec2(boxW, boxH) * 0.5f, b + glm::vec2(boxW, boxH) * 0.5f);
        // Altitude in feet, the last two digits rounded to 10 ft like a real readout.
        const int ft = int(std::lround(t.altitude * 3.28084f / 10.0f)) * 10;
        hud.text(b + glm::vec2(boxW * 0.5f - 8.0f * u, 0.0f), withThousands(ft).c_str(), big, 1.0f);
        const float x = b.x - boxW * 0.5f;
        float y = b.y + boxH * 0.5f + row;
        // Radar (above-ground) altitude when low.
        const float agl = t.heightAboveGround * 3.28084f;
        if (agl < 5000.0f) {
            hud.text({x, y}, ("R " + withThousands(int(std::lround(agl / 10.0f)) * 10)).c_str(), small);
        }
        y += row;
        std::snprintf(s, sizeof(s), "VV %+d", int(std::lround(t.verticalSpeed * 196.85f / 10.0f)) * 10);
        hud.text({x, y}, s, small);
        y += row;
        std::snprintf(s, sizeof(s), "GS %d", int(std::lround(t.groundSpeed * 1.94384f)));
        hud.text({x, y}, s, small);
        // Damage, under the altitude column.
        if (t.engineHealth < 0.999f) {
            y += row * 1.4f;
            std::snprintf(s, sizeof(s), "ENG %d%%", int(t.engineHealth * 100.0f));
            hud.text({x, y}, s, small);
        }
        if (t.wingHealth < 0.999f) {
            y += row;
            std::snprintf(s, sizeof(s), "WING %d%%", int(t.wingHealth * 100.0f));
            hud.text({x, y}, s, small);
        }
    }

    // --- Lower left: mode and configuration ----------------------------------------------------
    {
        const float x = c.x - colX - boxW * 0.5f;
        float y = c.y + 200.0f * u;
        hud.text({x, y}, in.autopilot ? "AUTO" : (in.aim ? "AIM" : "MAN"), small);
        y += row;
        std::snprintf(s, sizeof(s), "THR %d", int(std::lround(in.surfaces.throttle * 100.0f)));
        hud.text({x, y}, s, small);
        y += row;
        const float f = in.surfaces.flaps;
        hud.text({x, y}, f < 0.25f ? "FLAP UP" : f < 0.75f ? "FLAP 1/2" : "FLAP FULL", small);
        if (in.surfaces.brakes) {
            y += row;
            hud.text({x, y}, "BRK", small);
        }
        if (t.wheelsOnGround > 0) {
            y += row;
            hud.text({x, y}, "WOW", small);
        }
        if (in.combat && in.combat->armed) {
            y += row;
            if (in.combat->ammo > 0) {
                std::snprintf(s, sizeof(s), "GUN %d", in.combat->ammo);
                hud.text({x, y}, s, small);
            } else if (flash) {
                hud.text({x, y}, "GUN EMPTY", small);
            }
        }
        if (in.combat && in.combat->kills > 0) {
            y += row;
            std::snprintf(s, sizeof(s), "KILLS %d", in.combat->kills);
            hud.text({x, y}, s, small);
        }
    }

    // --- Guns: other airplanes, the target, the lead computing sight ----------------------------
    if (const game::CombatHud* cb = in.combat) {
        auto onScreen = [&](glm::vec2 p, float margin) { return p.x > margin && p.x < W - margin && p.y > margin && p.y < H - margin; };
        auto rangeText = [](float m) {
            char b[24];
            if (m < 995.0f) std::snprintf(b, sizeof(b), "%d M", int(std::lround(m / 10.0f)) * 10);
            else std::snprintf(b, sizeof(b), "%.1f KM", m / 1000.0f);
            return std::string(b);
        };
        // Other airplanes: small diamonds with their range.
        for (const auto& k : cb->contacts) {
            if (cb->target && glm::distance(k.position, cb->target->position) < 0.5f) continue; // the target, below
            if (k.downed && k.range > 1500.0f) continue;
            glm::vec2 p;
            if (!projection.point(k.position, p) || !onScreen(p, 10.0f * u)) continue;
            const float s6 = 6.0f * u;
            hud.polyline({{p.x, p.y - s6}, {p.x + s6, p.y}, {p.x, p.y + s6}, {p.x - s6, p.y}}, true);
            if (k.range < 8000.0f) hud.text({p.x, p.y + s6 + 12.0f * u}, rangeText(k.range), 11.0f * u, 0.5f);
        }
        if (cb->target) {
            const auto& tg = *cb->target;
            const float bh = 16.0f * u; // designator box half size
            glm::vec2 tp;
            const bool visible = projection.point(tg.position, tp) && onScreen(tp, 20.0f * u);
            if (visible) {
                hud.rect(tp - glm::vec2(bh), tp + glm::vec2(bh));
                if (tg.downed) {
                    hud.line(tp - glm::vec2(bh * 0.7f), tp + glm::vec2(bh * 0.7f));
                    hud.line(tp + glm::vec2(-bh, bh) * 0.7f, tp + glm::vec2(bh, -bh) * 0.7f);
                }
                // Next to the box only its range; the rest is in the target data block (lower right).
                hud.text({tp.x + bh + 6.0f * u, tp.y + bh}, rangeText(tg.range), 13.0f * u, 0.0f);
                // Hits: ticks out of the box's corners, fading.
                if (tg.hitFlash > 0.0f) {
                    hud.setColor(glm::vec4(glm::mix(col, glm::vec3(1.0f), 0.6f), settings.brightness * tg.hitFlash));
                    for (glm::vec2 d : {glm::vec2(1, 1), glm::vec2(-1, 1), glm::vec2(1, -1), glm::vec2(-1, -1)})
                        hud.line(tp + d * (bh + 4.0f * u), tp + d * (bh + 13.0f * u));
                    hud.setColor(glm::vec4(col, settings.brightness));
                }
            } else {
                // Off screen (or behind): an arrow at the edge of the field pointing to it, with its range.
                const glm::vec4 clip = in.viewProj * glm::vec4(tg.position, 1.0f);
                glm::vec2 d(clip.x * W, -clip.y * H);
                if (clip.w < 0.0f) d = -d;
                d = glm::length(d) > 1e-4f ? glm::normalize(d) : glm::vec2(0.0f, 1.0f);
                const float R = 220.0f * u;
                const glm::vec2 tip = c + d * R, side = perp(d) * (8.0f * u);
                hud.polyline({tip, tip - d * (16.0f * u) + side, tip - d * (16.0f * u) - side}, true);
                hud.text(c + d * (R - 34.0f * u), rangeText(tg.range), 13.0f * u, 0.5f);
            }
            // The lead computing sight.
            glm::vec2 pp;
            if (tg.lead && !tg.downed && project(*tg.lead, pp) && onScreen(pp, 20.0f * u)) {
                const float pr = 9.0f * u, rr = pr + 6.0f * u;
                hud.circle(pp, pr, 20);
                hud.circle(pp, 1.2f * u + 0.6f, 6);
                // Range ring: unwinds clockwise from 12 o'clock, a full turn at 1200 m.
                constexpr float kRingRange = 1200.0f;
                const float a0 = -0.5f * kPi;
                const float frac = std::clamp(tg.range / kRingRange, 0.0f, 1.0f);
                if (frac > 0.01f) hud.arc(pp, rr, a0, a0 + frac * 2.0f * kPi);
                const float ae = a0 + std::clamp(cb->effectiveRange / kRingRange, 0.0f, 1.0f) * 2.0f * kPi;
                const glm::vec2 ed(std::cos(ae), std::sin(ae));
                hud.line(pp + ed * (rr + 1.0f * u), pp + ed * (rr + 6.0f * u));
                // Dotted from the target to its pipper.
                if (visible) {
                    const glm::vec2 dd = pp - tp;
                    const float len = glm::length(dd);
                    if (len > bh * 1.5f + rr + 6.0f * u) {
                        const glm::vec2 n = dd / len;
                        hud.dashedLine(tp + n * (bh * 1.45f), pp - n * (rr + 3.0f * u), 6.0f * u, 5.0f * u);
                    }
                }
                // Nose in the pipper and the target in range.
                const bool onTarget = wlVisible && glm::distance(wl, pp) < pr * 1.5f;
                if (onTarget && tg.range < cb->effectiveRange && flash) hud.text({pp.x, pp.y - rr - 18.0f * u}, "SHOOT", 14.0f * u, 0.5f);
            }
        }
        // Target data block (lower right, across from the mode block): who, how far, closing speed,
        // aspect (0 = its tail, 180 = its nose towards us) and what is left of it.
        if (cb->target) {
            const auto& tg = *cb->target;
            const float x = c.x + colX - boxW * 0.5f;
            float y = c.y + 200.0f * u;
            hud.text({x, y}, tg.label + (tg.downed ? " DOWN" : ""), small);
            y += row;
            hud.text({x, y}, "RNG " + rangeText(tg.range), small);
            y += row;
            std::snprintf(s, sizeof(s), "VC %+d", int(std::lround(tg.closure * 1.94384f))); // knots, like the speed
            hud.text({x, y}, s, small);
            y += row;
            if (tg.aspect >= 0.0f) {
                std::snprintf(s, sizeof(s), "ASP %d", int(std::lround(tg.aspect)));
                hud.text({x, y}, s, small);
                y += row;
            }
            // What is left of it before it is out of the fight: a bar.
            const float bw = 90.0f * u, by = y - small * 0.35f;
            hud.rect({x, by - 4.0f * u}, {x + bw, by + 4.0f * u});
            if (tg.health > 0.01f) {
                const float width = hud.width();
                hud.setWidth(std::max(1.0f, 5.0f * u));
                hud.line({x + 2.0f * u, by}, {x + 2.0f * u + (bw - 4.0f * u) * tg.health, by});
                hud.setWidth(width);
            }
        }
        // Kill (or being shot down) message.
        if (!cb->message.empty() && cb->messageAge < 3.0f && (cb->messageAge > 1.5f || flash))
            hud.text({c.x, c.y - 250.0f * u}, cb->message, 26.0f * u, 0.5f);
    }

    // --- Bank scale (bottom) --------------------------------------------------------------------
    {
        const glm::vec2 o(c.x, c.y + 262.0f * u);
        const float R = 95.0f * u;
        for (int a : {-60, -45, -30, -20, -10, 0, 10, 20, 30, 45, 60}) {
            const float ar = float(a) * kDeg;
            const glm::vec2 d(std::sin(ar), std::cos(ar));
            const float len = (a == 0 || std::abs(a) == 30 || std::abs(a) == 60) ? 12.0f * u : 7.0f * u;
            hud.line(o + d * R, o + d * (R + len));
        }
        // The pointer follows the airplane's floor: right bank swings it left, like the model.
        const float b = std::clamp(t.bank, -75.0f * kDeg, 75.0f * kDeg);
        const glm::vec2 d(-std::sin(b), std::cos(b)), tn = perp(d);
        const glm::vec2 tip = o + d * (R - 2.0f * u);
        hud.polyline({tip, tip - d * (11.0f * u) + tn * (6.0f * u), tip - d * (11.0f * u) - tn * (6.0f * u)}, true);
    }

    // --- Warnings ---------------------------------------------------------------------------
    {
        const char* warning = nullptr;
        const float timeToImpact = t.verticalSpeed < -1.0f ? t.heightAboveGround / -t.verticalSpeed : 1e9f;
        if (t.wheelsOnGround == 0 && timeToImpact < 6.0f && t.heightAboveGround < 300.0f) warning = "PULL UP";
        else if (t.stalled && t.wheelsOnGround == 0) warning = "STALL";
        if (warning && flash) {
            const glm::vec2 p(c.x, c.y - 300.0f * u);
            const float h = 24.0f * u, w = hud.textWidth(warning, h);
            hud.text(p, warning, h, 0.5f);
            hud.rect(p - glm::vec2(w * 0.5f + 12.0f * u, h * 0.5f + 10.0f * u), p + glm::vec2(w * 0.5f + 12.0f * u, h * 0.5f + 10.0f * u));
        }
    }

    hud.draw(dl);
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
