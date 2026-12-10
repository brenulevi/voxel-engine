#version 460 core
// Coarse depth pre-pass (see VoxelRenderSettings::coarseDepth). Drawn at a fraction of the screen
// resolution, before the opaque pass, with MIN blending into an R32F target. For each coarse pixel
// it writes a distance (world units, along the ray) that no ray of the full-resolution pixels it
// stands for can hit anything before, so the opaque pass can start its rays there.
//
// Why it is conservative: a full-resolution ray R' is at most uFootprint radians from this pixel's
// ray R. If R' hits an opaque voxel at local distance t, R passes within t * uFootprint voxels of
// that voxel, at a distance <= t. The renderer picks the occupancy level so that one brick is at
// least that much for the whole box, so the brick R crosses there is the voxel's brick or one of
// its 26 neighbours, and bit 2 of the occupancy (kOccNearOpaque) is set in it. The march stops at
// the first such brick, so what it writes is <= t. The box is grown by the same margin (uDilate),
// so R meets it whenever R' meets the real box. Glass is not opaque (the opaque pass skips it);
// dithered and hidden terrain still counts (writing too small a distance only costs time).
in vec3 vLocalPos;

uniform usampler3D uVoxels; // unused here; bound like the other voxel passes
uniform vec3 uDims;
layout(binding = 16) uniform usampler3D uOccupancy;
uniform mat4 uInvModel;
uniform vec3 uCameraPos;
uniform float uVoxelSize;
uniform int uCoarseLevel;  // occupancy level to march (brick = 4 << level voxels); -1 = box only
uniform float uDilate;     // voxels the box was grown by (>= one brick of uCoarseLevel)

layout(location = 0) out float outDistance;

const uint kOccNearOpaque = 4u;

vec3 safeDir(vec3 d) { return mix(d, vec3(1e-6), equal(d, vec3(0.0))); }

vec2 intersectBounds(vec3 ro, vec3 invD, vec3 lo, vec3 hi) {
    vec3 t0 = (lo - ro) * invD, t1 = (hi - ro) * invD;
    vec3 tmin = min(t0, t1), tmax = max(t0, t1);
    return vec2(max(max(tmin.x, tmin.y), tmin.z), min(min(tmax.x, tmax.y), tmax.z));
}

void main() {
    vec3 ro = (uInvModel * vec4(uCameraPos, 1.0)).xyz;
    vec3 rd = safeDir(normalize(vLocalPos - ro));
    vec3 invD = 1.0 / rd;
    vec2 tb = intersectBounds(ro, invD, vec3(-uDilate), uDims + uDilate);
    if (tb.x > tb.y || tb.y < 0.0) discard;
    float t = max(tb.x, 0.0);
    if (uCoarseLevel < 0) { outDistance = t * uVoxelSize; return; }

    // DDA over the bricks of uCoarseLevel, from one brick before the grid to one after it.
    float B = float(4 << uCoarseLevel);
    ivec3 levelDims = textureSize(uOccupancy, uCoarseLevel);
    vec2 tg = intersectBounds(ro, invD, vec3(-B), vec3(levelDims) * B + B);
    if (tg.x > tg.y || tg.y < 0.0) discard;
    t = max(t, tg.x);
    float tEnd = min(tb.y, tg.y);
    vec3 rob = ro / B; // brick units; t stays in voxels
    ivec3 cell = clamp(ivec3(floor(rob + rd * (t / B + 1e-5))), ivec3(-1), levelDims);
    ivec3 stp = ivec3(sign(rd));
    vec3 tDelta = abs(invD) * B;
    vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - rob) * invD * B;
    int maxSteps = levelDims.x + levelDims.y + levelDims.z + 8;
    for (int i = 0; i < maxSteps; ++i) {
        // Bricks past the grid's sides read the nearest one inside: its neighbourhood covers theirs.
        uint o = texelFetch(uOccupancy, clamp(cell, ivec3(0), levelDims - 1), uCoarseLevel).r;
        if ((o & kOccNearOpaque) != 0u) { outDistance = t * uVoxelSize; return; }
        if (tMax.x < tMax.y && tMax.x < tMax.z) { t = tMax.x; tMax.x += tDelta.x; cell.x += stp.x; }
        else if (tMax.y < tMax.z)               { t = tMax.y; tMax.y += tDelta.y; cell.y += stp.y; }
        else                                    { t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; }
        if (t > tEnd || any(lessThan(cell, ivec3(-1))) || any(greaterThan(cell, levelDims))) discard;
    }
    outDistance = t * uVoxelSize; // out of steps: still a lower bound
}
