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
uniform mat4 uInvViewProj;
uniform int uSSAOEnabled;
uniform int uShowAO;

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
    float ao = uSSAOEnabled != 0 ? texture(uAO, suv).r : 1.0;
    if (uShowAO != 0) { fragColor = vec4(vec3(ao), 1.0); return; }

    vec3 color = texture(uDirect, suv).rgb + texture(uAmbient, suv).rgb * ao;
    if (texture(uNormal, suv).a > 0.0) { // geometry, not sky
        vec4 w = uInvViewProj * vec4(suv * 2.0 - 1.0, texture(uDepth, suv).r, 1.0);
        color = applyFog(color, w.xyz / w.w);
    }
    color = color * texture(uGlassTransmittance, uv).rgb + texture(uGlassRadiance, uv).rgb;
    fragColor = vec4(toneMap(color), 1.0);
}
