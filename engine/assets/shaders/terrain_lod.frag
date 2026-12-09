#version 460 core
// Far terrain. Lit like the voxels (sun shadows, sky, point lights). Hidden wherever a
// full-detail voxel tile is loaded, so the two never overlap.
in vec3 vWorldPos;
in vec3 vNormal;
in vec3 vColor;

#include "lighting.glsl"

uniform sampler2D uTileMask;  // 1 where a voxel tile is loaded; texel = one tile
uniform ivec2 uMaskOrigin;    // tile coordinate of texel (0, 0)
uniform int uMaskSize;
uniform float uTileSize;      // meters

layout(location = 0) out vec4 outDirect;
layout(location = 1) out vec4 outAmbient;
layout(location = 2) out vec4 outNormal;

void main() {
    ivec2 t = ivec2(floor(vWorldPos.xz / uTileSize)) - uMaskOrigin;
    if (all(greaterThanEqual(t, ivec2(0))) && all(lessThan(t, ivec2(uMaskSize))) && texelFetch(uTileMask, t, 0).r > 0.5)
        discard;

    vec3 n = normalize(vNormal);
    vec3 albedo = vColor;
    float ndl = max(dot(n, uSunDir), 0.0);
    vec3 shadow = ndl > 0.0 ? sunShadow(vWorldPos + n * 0.05, n) : vec3(0.0);
    vec3 v = normalize(uCameraPos - vWorldPos);
    vec3 direct = albedo * uSunColor * ndl * shadow + pointLighting(vWorldPos, n, v, albedo, vec3(0.04), 8.0);
    vec3 tint = cascadeTint(vWorldPos);
    outDirect = vec4(direct * tint, 1.0);
    outAmbient = vec4(albedo * skyAmbient(n) * tint, 1.0);
    outNormal = vec4(n * 0.5 + 0.5, 1.0);
}
