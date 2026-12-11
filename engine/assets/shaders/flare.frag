#version 460 core
// Lens flare element shapes (see FlareElement in LensFlare.h). Added to the display-space frame.
in vec2 vLocal;
flat in vec4 vColor;
flat in vec4 vParams;
flat in vec2 vHalf;
uniform float uChromatic;
uniform float uAspect;
out vec4 fragColor;

const float PI = 3.14159265;

// Radius of a regular n-gon (circumradius 1) in direction a: 1 at the corners, cos(pi/n) mid-edge.
float polygonRadius(float a, float n) {
    float sector = 2.0 * PI / n;
    float m = mod(a, sector) - 0.5 * sector;
    return cos(PI / n) / cos(m);
}

// Element brightness at local position q (-1..1), shapes Disc, Ring, Polygon.
float ghost(int shape, vec2 q, float sides, float soft) {
    float r = length(q);
    if (shape == 2) { // Ring
        float t = abs(r - (1.0 - soft)) / soft;
        return max(1.0 - t * t, 0.0);
    }
    float p = shape == 3 ? r / polygonRadius(atan(q.y, q.x) + PI / 2.0, sides) : r;
    float body = 1.0 - smoothstep(1.0 - soft, 1.0, p);
    return body * (0.55 + 0.45 * smoothstep(0.3, 1.0, p)); // brighter toward the rim, like a real ghost
}

vec3 spectrum(float t) { // 0 = red (outside) .. 1 = violet (inside)
    return clamp(vec3(1.5 - abs(4.0 * t - 1.0), 1.5 - abs(4.0 * t - 2.0), 1.5 - abs(4.0 * t - 3.0)), 0.0, 1.0);
}

void main() {
    int shape = int(vParams.x + 0.5);
    float sides = vParams.y, soft = vParams.z;
    vec2 q = vLocal;
    float r = length(q);
    vec3 c;
    if (shape == 7) { // veiling glare: even wash over the screen
        c = vec3(1.0);
    } else if (shape == 0) { // Glow
        float f = pow(max(1.0 - r, 0.0), 3.0) + 0.6 * exp(-r * 18.0);
        c = vec3(f);
    } else if (shape == 4) { // Starburst: thin rays plus fainter in-between ones
        vec2 qa = q * vec2(1.0, 1.0); // quad is already square on screen
        float a = atan(qa.y, qa.x);
        float fall = pow(max(1.0 - r, 0.0), 2.0);
        float rays = pow(abs(cos(a * sides * 0.5)), 120.0) + 0.35 * pow(abs(cos(a * sides * 1.5 + 0.4)), 200.0);
        c = vec3(rays * fall + 0.25 * exp(-r * 10.0));
    } else if (shape == 5) { // Streak: horizontal line
        float f = pow(max(1.0 - abs(q.x), 0.0), 2.5) * exp(-q.y * q.y * 5.0);
        c = vec3(f);
    } else if (shape == 6) { // Halo: rainbow ring
        float t = (r - (1.0 - soft)) / soft;
        float f = max(1.0 - t * t, 0.0);
        c = f * mix(vec3(1.0), spectrum(clamp(0.5 - 0.5 * t, 0.0, 1.0)), 0.7);
    } else { // Disc, Ring, Polygon, with a chromatic fringe: red slightly bigger than blue
        float ch = uChromatic * 0.08;
        c = vec3(ghost(shape, q * (1.0 - ch), sides, soft), ghost(shape, q, sides, soft),
                 ghost(shape, q * (1.0 + ch), sides, soft));
    }
    vec3 outc = c * vColor.rgb * vColor.a;
    if (max(outc.r, max(outc.g, outc.b)) < 1e-4) discard;
    fragColor = vec4(outc, 1.0);
}
