#version 460 core
// Combines the scene buffers: (direct + ambient * AO) with fog, the clouds behind the nearest glass,
// the glass, the clouds in front of it, then tone mapping.
in vec2 vNdc;

#include "lighting.glsl"
#include "clouds_upsample.glsl"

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

// toneMap() undone (for display values below 1).
vec3 inverseToneMap(vec3 d) {
    vec3 y = pow(clamp(d, 0.0, 0.999), vec3(2.2));
    vec3 a = 2.51 - 2.43 * y, b = 0.03 - 0.59 * y, c = -0.14 * y;
    return (-b + sqrt(b * b - 4.0 * a * c)) / (2.0 * a) / uExposure;
}

// Clouds (premultiplied HDR light, transmittance) over a tone-mapped color.
vec3 blendClouds(vec3 display, vec4 cloud) {
    float T = cloud.a;
    if (T > 0.998) return display;
    return toneMap(cloud.rgb / max(1.0 - T, 1e-3)) * (1.0 - T) + display * T;
}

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
    // Clouds: those behind the glass under it, those in front of it over it.
    float depth = texture(uDepth, uv).r;
    float dist = 1e6;
    if (depth > 0.0) {
        vec4 w = uInvViewProj * vec4(vNdc, depth, 1.0);
        dist = length(w.xyz / w.w);
    }
    vec4 cloudBack, cloudFront;
    cloudsAt(uv, dist, cloudBack, cloudFront);
    vec3 glassT = texture(uGlassTransmittance, uv).rgb, glassR = texture(uGlassRadiance, uv).rgb;
    vec3 display;
    if (cloudBack.a > 0.998) {
        display = toneMap(color * glassT + glassR);
    } else {
        // Clouds blend over the tone-mapped image (that's their look). Behind glass, go back to
        // linear light for the glass, so it shows over the clouds as it does over anything else.
        display = blendClouds(toneMap(color), cloudBack);
        if (glassR != vec3(0.0) || glassT != vec3(1.0)) display = toneMap(inverseToneMap(display) * glassT + glassR);
    }
    fragColor = vec4(blendClouds(display, cloudFront), 1.0);
}
