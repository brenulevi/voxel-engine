// Shared voxel raymarching code. Included by the voxel, glass, sun shadow and point shadow shaders.
uniform usampler3D uVoxels;  // palette index per voxel, 0 = empty
uniform vec3 uDims;
uniform sampler2D uPalette;   // 256x1, sRGB -> linear on fetch
uniform sampler2D uMaterials; // 256x1: roughness, metallic, emissive / 10, see-through (1 glass, 0.6 water)
uniform float uVoxelSize;     // edge of one voxel (m)
// Coarse occupancy for empty-space skipping (see GpuVolume): a texel of level l covers a
// (4 << l)^3 brick of voxels; bit 0 = the brick holds any voxel, bit 1 = an opaque one.
layout(binding = 16) uniform usampler3D uOccupancy;
uniform int uSkipEmpty = 1; // 0 = plain per-voxel DDA (for comparisons)
const uint kOccAny = 1u, kOccOpaque = 2u;
#ifndef MARCH_SKIP
#define MARCH_SKIP(cell, v) false // voxel_glass.frag: water above the wave surface is passed through
#endif
#ifndef MARCH_STEP
#define MARCH_STEP() // voxel.frag counts DDA iterations with this (fragment counters)
#endif

bool insideGrid(ivec3 c) {
    return all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, ivec3(uDims)));
}

uint voxelAt(ivec3 c) {
    return texelFetch(uVoxels, c, 0).r;
}

// See-through voxel: glass or water. Both are skipped by the opaque pass and drawn by the glass pass.
bool isGlass(uint v) {
    return texelFetch(uMaterials, ivec2(int(v), 0), 0).a > 0.3;
}

bool isWater(uint v) {
    float a = texelFetch(uMaterials, ivec2(int(v), 0), 0).a;
    return a > 0.3 && a < 0.8;
}

// Solid for ambient occlusion: glass doesn't darken its neighbours.
bool solidAt(ivec3 c) {
    if (!insideGrid(c)) return false;
    uint v = voxelAt(c);
    return v != 0u && !isGlass(v);
}

vec3 safeDir(vec3 d) {
    return mix(d, vec3(1e-6), equal(d, vec3(0.0))); // avoid division by zero
}

vec2 intersectBox(vec3 ro, vec3 invD) {
    vec3 t0 = (vec3(0.0) - ro) * invD;
    vec3 t1 = (uDims - ro) * invD;
    vec3 tmin = min(t0, t1), tmax = max(t0, t1);
    return vec2(max(max(tmin.x, tmin.y), tmin.z), min(min(tmax.x, tmax.y), tmax.z));
}

// Side in voxels of the biggest brick around cell (16, 8 or 4) with nothing matching mask in it,
// or 0 when its 4^3 brick has something.
int emptyBrickSize(ivec3 cell, uint mask) {
    ivec3 b = cell >> 2;
    // All three levels at once: they are tiny and cached, and this way the fetches overlap.
    uint o0 = texelFetch(uOccupancy, b, 0).r, o1 = texelFetch(uOccupancy, b >> 1, 1).r, o2 = texelFetch(uOccupancy, b >> 2, 2).r;
    return (o0 & mask) != 0u ? 0 : (o1 & mask) != 0u ? 4 : (o2 & mask) != 0u ? 8 : 16;
}

// Moves the DDA from a cell inside an empty brick of side bs to the first cell past the brick, the
// one stepping voxel by voxel would reach: t = where the ray enters it, exitAxis = 1 on the axis of
// the face it leaves through. Written without indexing vectors by a runtime axis: on NVIDIA that
// moves them to local memory and made the skip slower than the voxel steps it saves.
void skipBrick(vec3 ro, vec3 rd, vec3 invD, vec3 tDelta, ivec3 stp, int bs, inout ivec3 cell,
               out vec3 tMax, out float t, out vec3 exitAxis) {
    ivec3 lo = cell & ~(bs - 1), hi = lo + bs - 1;
    bvec3 pos = greaterThan(stp, ivec3(0));
    vec3 tb = (vec3(mix(lo, hi + 1, pos)) - ro) * invD; // exit planes of the brick
    exitAxis = (tb.x < tb.y && tb.x < tb.z) ? vec3(1, 0, 0) : (tb.y < tb.z ? vec3(0, 1, 0) : vec3(0, 0, 1));
    t = dot(tb, exitAxis);
    ivec3 c = clamp(ivec3(floor(ro + rd * t)), lo, hi);
    ivec3 e = ivec3(exitAxis);
    c = c * (1 - e) + mix(lo - 1, hi + 1, pos) * e;
    tMax = (vec3(c) + vec3(pos) - ro) * invD;
    // floor() can land a cell off next to a voxel plane; settle the other two axes with the plane
    // times the DDA itself uses, so the walk carries on exactly as if it had stepped there.
    vec3 other = 1.0 - exitAxis;
    vec3 fwd = other * vec3(lessThan(tMax, vec3(t))) * vec3(notEqual(c, mix(lo, hi, pos)));
    vec3 back = other * (1.0 - fwd) * vec3(greaterThan(tMax - tDelta, vec3(t))) * vec3(notEqual(c, mix(hi, lo, pos)));
    c += ivec3(fwd - back) * stp;
    tMax += (fwd - back) * tDelta;
    cell = c;
}

// DDA (Amanatides & Woo). Returns true on hit; cell/normal/t describe the first solid voxel.
// With skipGlass, glass voxels are passed through (the opaque pass; glass is drawn afterwards).
// Empty 16/8/4-voxel bricks are crossed in one step (same result as walking through them).
bool march(vec3 ro, vec3 rd, float tStart, float tEnd, int maxSteps, bool skipGlass,
           out ivec3 cell, out vec3 normal, out float t) {
    vec3 invD = 1.0 / rd;
    vec3 p = ro + rd * (tStart + 1e-4);
    cell = clamp(ivec3(floor(p)), ivec3(0), ivec3(uDims) - 1);
    ivec3 stp = ivec3(sign(rd));
    vec3 tDelta = abs(invD);
    vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - ro) * invD;
    t = tStart;
    normal = vec3(0.0);
    uint mask = skipGlass ? kOccOpaque : kOccAny;
    bool skip = uSkipEmpty != 0;
    ivec3 brick = ivec3(-1); // 4^3 brick last found occupied

    for (int i = 0; i < maxSteps; ++i) {
        MARCH_STEP();
        if (skip && (cell >> 2) != brick) {
            int bs = emptyBrickSize(cell, mask);
            if (bs > 0) {
                vec3 axis;
                skipBrick(ro, rd, invD, tDelta, stp, bs, cell, tMax, t, axis);
                normal = -vec3(stp) * axis;
                if (t > tEnd || !insideGrid(cell)) return false;
                continue;
            }
            brick = cell >> 2;
        }
        uint v = voxelAt(cell);
        if (v != 0u && !(skipGlass && isGlass(v)) && !MARCH_SKIP(cell, v)) return true;
        if (tMax.x < tMax.y && tMax.x < tMax.z) {
            t = tMax.x; tMax.x += tDelta.x; cell.x += stp.x; normal = vec3(-stp.x, 0, 0);
        } else if (tMax.y < tMax.z) {
            t = tMax.y; tMax.y += tDelta.y; cell.y += stp.y; normal = vec3(0, -stp.y, 0);
        } else {
            t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; normal = vec3(0, 0, -stp.z);
        }
        if (t > tEnd || !insideGrid(cell)) return false;
    }
    return false;
}

// Normal of the box face a ray entered through (for rays that start inside a solid voxel).
vec3 entryNormal(vec3 ro, vec3 rd) {
    vec3 invD = 1.0 / rd;
    vec3 tmin = min((vec3(0.0) - ro) * invD, (uDims - ro) * invD);
    return (tmin.x > tmin.y && tmin.x > tmin.z) ? vec3(-sign(rd.x), 0, 0)
         : (tmin.y > tmin.z) ? vec3(0, -sign(rd.y), 0) : vec3(0, 0, -sign(rd.z));
}

float hash(ivec3 c) {
    uint h = uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^ uint(c.z) * 83492791u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float(h & 0xFFFFu) / 65535.0;
}

// How much light one voxel-length of glass lets through. Uses the hue of the glass color, not its
// brightness, so pale glass stays clear and strongly colored glass gives strongly colored light.
vec3 glassTransmittance(uint v) {
    vec3 c = texelFetch(uPalette, ivec2(int(v), 0), 0).rgb;
    vec3 hue = c / max(max(c.r, c.g), max(c.b, 1e-3));
    return mix(vec3(1.0), hue, 0.3) * 0.97;
}

// Water absorbs per meter, red first: clear in the shallows, blue-green, then dark when deep.
const vec3 kWaterExtinction = vec3(0.38, 0.085, 0.06);

// Light let through by `len` voxel-lengths of the see-through voxel v.
vec3 seeThroughTransmittance(uint v, float len) {
    if (isWater(v)) return exp(-kWaterExtinction * (max(len, 0.0) * uVoxelSize));
    return pow(glassTransmittance(v), vec3(max(len, 0.0)));
}

// Shadow ray: passes through glass (multiplying T by its transmittance) and stops at the first
// opaque voxel. Returns true when blocked, with t = where the opaque voxel was entered.
// glassT = where the first glass voxel was entered, or -1 if the ray met no glass.
uniform int uShadowOpaqueOnly = 0; // 1: see-through voxels cast no tint, and their bricks are skipped (terrain water)
bool marchShadow(vec3 ro, vec3 rd, float tStart, float tEnd, int maxSteps,
                 inout vec3 T, out float t, out float glassT) {
    vec3 invD = 1.0 / rd;
    vec3 p = ro + rd * (tStart + 1e-4);
    ivec3 cell = clamp(ivec3(floor(p)), ivec3(0), ivec3(uDims) - 1);
    ivec3 stp = ivec3(sign(rd));
    vec3 tDelta = abs(invD);
    vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - ro) * invD;
    t = tStart;
    glassT = -1.0;
    bool skip = uSkipEmpty != 0;
    ivec3 brick = ivec3(-1);

    for (int i = 0; i < maxSteps; ++i) {
        if (skip && (cell >> 2) != brick) {
            int bs = emptyBrickSize(cell, uShadowOpaqueOnly != 0 ? kOccOpaque : kOccAny); // glass bricks are walked (they tint the light)
            if (bs > 0) {
                vec3 axis;
                skipBrick(ro, rd, invD, tDelta, stp, bs, cell, tMax, t, axis);
                if (t > tEnd || !insideGrid(cell)) return false;
                continue;
            }
            brick = cell >> 2;
        }
        uint v = voxelAt(cell);
        if (v != 0u) {
            if (!isGlass(v)) return true;
        }
        if (v != 0u && uShadowOpaqueOnly == 0) {
            if (glassT < 0.0) glassT = t;
            // Weight by the distance travelled inside this voxel, so a slanted ray through a pane
            // gets the same tint wherever it crosses voxel boundaries.
            float tExit = min(min(tMax.x, tMax.y), tMax.z);
            T *= seeThroughTransmittance(v, tExit - t);
        }
        if (tMax.x < tMax.y && tMax.x < tMax.z) { t = tMax.x; tMax.x += tDelta.x; cell.x += stp.x; }
        else if (tMax.y < tMax.z)               { t = tMax.y; tMax.y += tDelta.y; cell.y += stp.y; }
        else                                    { t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; }
        if (t > tEnd || !insideGrid(cell)) return false;
    }
    return false;
}
