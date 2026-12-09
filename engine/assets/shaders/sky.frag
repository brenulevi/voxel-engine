#version 460 core
in vec2 vNdc;

#include "lighting.glsl"

uniform mat4 uInvViewProj;

layout(location = 0) out vec4 outDirect;
layout(location = 1) out vec4 outAmbient;
layout(location = 2) out vec4 outNormal;

void main() {
    vec4 far = uInvViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 dir = normalize(far.xyz / far.w - uCameraPos);
    outDirect = vec4(skyColor(dir), 1.0);
    outAmbient = vec4(0.0);
    outNormal = vec4(0.0); // alpha 0 marks sky for SSAO and fog
}
