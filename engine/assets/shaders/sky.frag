#version 460 core
in vec2 vNdc;

#include "lighting.glsl"

// Camera-relative (rotation only): unprojecting with the full view matrix loses the ray's direction
// to float precision a few km from the origin, and the sun shakes (and goes blocky) as you move.
uniform mat4 uInvViewProj;

layout(location = 0) out vec4 outDirect;
layout(location = 1) out vec4 outAmbient;
layout(location = 2) out vec4 outNormal;

void main() {
    vec4 p = uInvViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 dir = normalize(p.xyz / p.w);
    outDirect = vec4(skyColor(dir), 1.0);
    outAmbient = vec4(0.0);
    outNormal = vec4(0.0); // alpha 0 marks sky for SSAO and fog
}
