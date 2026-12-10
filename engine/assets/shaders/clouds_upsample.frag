#version 460 core
// Upsamples the low-resolution clouds to full resolution and blends them over the composited
// frame (blend ONE, SRC_ALPHA). Of the 4 nearest low-res texels, the ones whose scene distance
// matches this pixel's win, so clouds don't bleed over terrain edges.
in vec2 vNdc;

#include "lighting.glsl"

uniform sampler2D uCloudColor; // rgb light (premultiplied, HDR), a transmittance
uniform sampler2D uCloudDist;  // scene distance the low-res pixel used
uniform sampler2D uSceneDepth;
uniform mat4 uInvViewProj;     // camera-relative: view without the translation
uniform vec2 uLowSize;

out vec4 fragColor;

void main() {
    vec2 uv = vNdc * 0.5 + 0.5;
    float depth = texelFetch(uSceneDepth, ivec2(gl_FragCoord.xy), 0).r;
    float dist = 1e6;
    if (depth > 0.0) {
        vec4 w = uInvViewProj * vec4(vNdc, depth, 1.0);
        dist = length(w.xyz / w.w); // camera-relative
    }

    vec2 lp = uv * uLowSize - 0.5;
    ivec2 i0 = ivec2(floor(lp));
    vec2 f = fract(lp);
    ivec2 maxI = ivec2(uLowSize) - 1;
    vec4 sum = vec4(0.0);
    float wsum = 0.0;
    vec4 best = vec4(0.0, 0.0, 0.0, 1.0);
    float bestDiff = 1e30;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
            ivec2 p = clamp(i0 + ivec2(x, y), ivec2(0), maxI);
            vec4 c = texelFetch(uCloudColor, p, 0);
            float d = texelFetch(uCloudDist, p, 0).r;
            float diff = abs(d - dist) / max(min(d, dist), 1.0);
            float wb = (x == 1 ? f.x : 1.0 - f.x) * (y == 1 ? f.y : 1.0 - f.y);
            float w = wb / (0.02 + diff);
            sum += c * w;
            wsum += w;
            if (diff < bestDiff) { bestDiff = diff; best = c; }
        }
    vec4 c = wsum > 1e-4 ? sum / wsum : best;

    float T = c.a;
    if (T > 0.998) discard;
    vec3 lum = c.rgb / max(1.0 - T, 1e-3);
    fragColor = vec4(toneMap(lum) * (1.0 - T), T);
}
