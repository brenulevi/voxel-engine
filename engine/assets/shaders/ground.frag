#version 460 core
// Ground plane at y = 0 with a 1 m / 10 m grid. Receives sun shadows.
in vec3 vWorldPos;

#include "lighting.glsl"

layout(location = 0) out vec4 outDirect;
layout(location = 1) out vec4 outAmbient;
layout(location = 2) out vec4 outNormal;

float gridLines(vec2 p, float spacing) {
    vec2 coord = p / spacing;
    vec2 d = fwidth(coord);
    vec2 g = abs(fract(coord - 0.5) - 0.5) / d;
    return 1.0 - min(min(g.x, g.y), 1.0);
}

void main() {
    vec2 p = vWorldPos.xz;
    vec3 albedo = vec3(0.14, 0.15, 0.14);
    albedo = mix(albedo, vec3(0.19), gridLines(p, 1.0) * 0.5);
    albedo = mix(albedo, vec3(0.26), gridLines(p, 10.0));
    if (abs(p.x) < 0.03) albedo = vec3(0.15, 0.15, 0.6); // Z axis
    if (abs(p.y) < 0.03) albedo = vec3(0.6, 0.15, 0.15); // X axis

    vec3 n = vec3(0.0, 1.0, 0.0);
    float ndl = max(uSunDir.y, 0.0);
    vec3 shadow = sunShadow(vWorldPos, n);
    vec3 tint = cascadeTint(vWorldPos);
    vec3 v = normalize(uCameraPos - vWorldPos);
    vec3 direct = albedo * uSunColor * ndl * shadow + pointLighting(vWorldPos, n, v, albedo, vec3(0.04), 8.0);
    outDirect = vec4(direct * tint, 1.0);
    outAmbient = vec4(albedo * skyAmbient(n) * tint, 1.0);
    outNormal = vec4(n * 0.5 + 0.5, 1.0);
}
