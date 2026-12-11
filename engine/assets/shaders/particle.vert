#version 460 core
// Voxel particles: one axis-aligned cube per instance, 36 vertices made from gl_VertexID (flat faces).
struct Particle {
    vec4 posSize;       // xyz center, w edge (m)
    vec4 colorEmissive; // rgb linear, a emissive
};
layout(std430, binding = 3) readonly buffer Particles { Particle uParticles[]; };

uniform mat4 uViewProj;

out vec3 vWorldPos;
flat out vec3 vNormal;
flat out vec4 vColor;

const ivec3 kFaceNormal[6] = ivec3[](ivec3(1, 0, 0), ivec3(-1, 0, 0), ivec3(0, 1, 0), ivec3(0, -1, 0), ivec3(0, 0, 1), ivec3(0, 0, -1));

void main() {
    Particle p = uParticles[gl_InstanceID];
    int face = gl_VertexID / 6, corner = gl_VertexID % 6;
    // Two triangles per face, counter-clockwise seen from outside.
    const vec2 kQuad[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
    vec3 n = vec3(kFaceNormal[face]);
    vec3 u = abs(n.x) > 0.5 ? vec3(0, 1, 0) : vec3(1, 0, 0);
    vec3 v = cross(n, u);
    vec2 q = kQuad[corner];
    vec3 local = (n + u * q.x + v * q.y) * 0.5;
    vWorldPos = p.posSize.xyz + local * p.posSize.w;
    vNormal = n;
    vColor = p.colorEmissive;
    gl_Position = uViewProj * vec4(vWorldPos, 1.0);
}
