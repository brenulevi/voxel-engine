#version 460 core
// Combines the scene buffers: (direct + ambient * AO) seen through glass, then fog and tone mapping.
in vec2 vNdc;

#include "lighting.glsl"

uniform sampler2D uDirect;
uniform sampler2D uAmbient;
uniform sampler2D uNormal;
uniform sampler2D uDepth;
uniform sampler2D uAO;
uniform sampler2D uGlassRadiance;      // light added by glass in front of the scene
uniform sampler2D uGlassTransmittance; // how much of the scene shows through that glass
uniform sampler2D uGlassRefract;       // xy = refracted screen position, z = glass depth, w = valid
uniform mat4 uInvViewProj; // camera-relative (rotation only), see sky.frag
uniform int uSSAOEnabled;
uniform int uShowAO;
uniform int uAOScale;          // AO texture resolution divisor (1 or 2)

// Half-res AO: bilinear over the 4 nearest AO texels, weighted by how well the depth each was
// computed at (the full-res texel at 2x its index) matches this pixel's depth.
float upsampleAO(vec2 uv) {
    ivec2 aoSize = textureSize(uAO, 0);
    vec2 f = uv * vec2(aoSize) - 0.5;
    ivec2 base = ivec2(floor(f));
    vec2 t = f - vec2(base);
    ivec2 fullMax = textureSize(uDepth, 0) - 1;
    float d = texture(uDepth, uv).r; // reversed Z: relative depth difference ~ relative distance difference
    float sum = 0.0, wsum = 0.0, best = 1.0, bestDiff = 1e9;
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1);
        ivec2 q = clamp(base + o, ivec2(0), aoSize - 1);
        float dq = texelFetch(uDepth, min(q * uAOScale, fullMax), 0).r;
        float rel = abs(dq - d) / max(d, 1e-7);
        float a = texelFetch(uAO, q, 0).r;
        float wb = (o.x == 1 ? t.x : 1.0 - t.x) * (o.y == 1 ? t.y : 1.0 - t.y);
        float w = wb * (1.0 / (1.0 + rel * 200.0));
        sum += a * w; wsum += w;
        if (rel < bestDiff) { bestDiff = rel; best = a; }
    }
    return wsum > 1e-4 ? sum / wsum : best;
}

out vec4 fragColor;

void main() {
    vec2 uv = vNdc * 0.5 + 0.5;
    // Behind glass, read the scene where the refracted ray lands, unless something in front of
    // the glass is there (screen-space refraction can only show what's on screen).
    vec2 suv = uv;
    vec4 rf = texture(uGlassRefract, uv);
    if (rf.w > 0.0) {
        vec2 r = clamp(rf.xy, vec2(0.0), vec2(1.0));
        if (texture(uDepth, r).r < rf.z) suv = r; // reversed Z: smaller is farther
    }
    float ao = uSSAOEnabled == 0 ? 1.0 : (uAOScale > 1 ? upsampleAO(suv) : texture(uAO, suv).r);
    if (uShowAO != 0) { fragColor = vec4(vec3(ao), 1.0); return; }

    vec3 color = texture(uDirect, suv).rgb + texture(uAmbient, suv).rgb * ao;
    // Geometry, not sky. Alpha 0.5 is opaque far water: unfogged, like the see-through water's
    // reflection and scattering (drawn after the fog), so both look the same.
    float na = texture(uNormal, suv).a;
    if (na > 0.75) {
        vec4 w = uInvViewProj * vec4(suv * 2.0 - 1.0, texture(uDepth, suv).r, 1.0);
        color = applyFog(color, w.xyz / w.w + uCameraPos);
    }
    color = color * texture(uGlassTransmittance, uv).rgb + texture(uGlassRadiance, uv).rgb;
    fragColor = vec4(toneMap(color), 1.0);
}
