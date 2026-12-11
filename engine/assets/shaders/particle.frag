#version 460 core
// Voxel particles into the scene buffers, lit like voxels (sun with shadows, sky, point lights).
in vec3 vWorldPos;
flat in vec3 vNormal;
flat in vec4 vColor;

#include "voxel_common.glsl"
#include "lighting.glsl"
#include "surface.glsl"

layout(location = 0) out vec4 outDirect;
layout(location = 1) out vec4 outAmbient;
layout(location = 2) out vec4 outNormal;

void main() {
    vec3 n = vNormal;
    vec3 shadow = dot(n, uSunDir) > 0.0 ? sunShadow(vWorldPos + n * 0.02, n) : vec3(0.0);
    vec3 direct, ambient;
    shadeSurface(vColor.rgb, 0.6, 0.0, false, n, vWorldPos, shadow, 1.0, direct, ambient);
    direct += vColor.rgb * vColor.a;
    vec3 tint = cascadeTint(vWorldPos);
    outDirect = vec4(direct * tint, 1.0);
    outAmbient = vec4(ambient * tint, 1.0);
    outNormal = vec4(n * 0.5 + 0.5, 1.0);
}
