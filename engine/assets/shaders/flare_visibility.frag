#version 460 core
// How much of the sun is visible, 0..1, into a 1x1 target (LensFlareRenderer). The scene depth is
// sampled over a disc around the sun: sky (depth 0, reversed Z) counts as open, anything else
// blocks; points off screen count as blocked, so the flare fades as the sun leaves the frame.
// Clouds dim it by their transmittance at the sun.
uniform sampler2D uDepth;
uniform sampler2D uClouds; // r = total cloud transmittance
uniform int uHasClouds;
uniform vec2 uSunUv;
uniform vec2 uRadius; // disc radius in uv
out vec4 fragColor;

void main() {
    const int kRings = 4, kPerRing = 12;
    float open = 0.0, total = 0.0;
    for (int r = 0; r <= kRings; ++r) {
        int n = r == 0 ? 1 : kPerRing;
        float rr = float(r) / float(kRings);
        for (int i = 0; i < n; ++i) {
            float a = 6.2831853 * (float(i) + 0.5 * float(r & 1)) / float(n);
            vec2 uv = uSunUv + vec2(cos(a), sin(a)) * rr * uRadius;
            float w = 1.0 - 0.5 * rr; // the middle counts more
            total += w;
            if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0))) &&
                textureLod(uDepth, uv, 0.0).r <= 0.0)
                open += w;
        }
    }
    float v = open / total;
    if (uHasClouds != 0) v *= textureLod(uClouds, clamp(uSunUv, vec2(0.0), vec2(1.0)), 0.0).r;
    fragColor = vec4(v, 0.0, 0.0, 1.0);
}
