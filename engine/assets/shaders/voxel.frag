#version 460 core
// Opaque pass: raymarches one voxel object and shades the first opaque hit. Glass is skipped
// here and drawn over the result by voxel_glass.frag.
in vec3 vLocalPos;

#ifdef VOXEL_FRONT_FACES
// voxel_front.frag: the box's front faces are rasterized (camera outside the box). The hit is
// never nearer than the face, and with reversed Z nearer means larger depth, so the depth written
// is <= the rasterized depth. Declaring that lets the GPU reject hidden fragments before the DDA.
layout(depth_less) out float gl_FragDepth;
#endif

#ifdef VOXEL_COUNT
// voxel_count.frag: a diagnostic replay of the main pass that counts what fragments do (see
// VoxelRenderSettings::countFragments). It draws nothing; the depth test is emulated in a uint
// image (early test on the rasterized depth for front-face boxes, as the GPU does with
// conservative depth), because a shader with atomics would otherwise lose early depth testing.
layout(std430, binding = 7) buffer FragmentCounters { uint uFragCounters[]; }; // 10 per terrain role
layout(r32ui, binding = 0) uniform coherent uimage2D uSoftDepth;
uniform int uEmulateEarlyZ;
int gSteps = 0;
#define MARCH_STEP() ++gSteps
#endif

#include "voxel_common.glsl"
#include "lighting.glsl"
#include "surface.glsl"

uniform mat4 uViewProj;
uniform mat4 uModel;
uniform mat4 uInvModel;
uniform int uSelfShadows;
uniform int uAmbientOcclusion;
uniform int uShowNormals;
uniform int uSmoothNormals; // shade with the local surface direction instead of the cube face
uniform int uTerrainRole;   // 0 not terrain, 1 near tile, 2 far (LOD) tile; see surface.glsl
uniform int uTerrainEarlyTest = 1; // reject terrain fragments before the march when possible
// Coarse depth pre-pass (voxel_coarse.frag): per coarse pixel, a world distance no ray of this
// pixel can hit anything before. Rays start there (less one voxel, against rounding).
uniform int uCoarseDepth = 0;
layout(binding = 17) uniform sampler2D uCoarseDistance;
uniform vec2 uCoarseScale; // coarse pixels per full-resolution pixel

// Fragment counter slots (per terrain role).
const int kCountFragments = 0, kCountEarlyZ = 1, kCountMiss = 2, kCountLateReject = 3, kCountEarlyReject = 4,
          kCountWritten = 5, kCountSteps = 6, kCountLateRejectSteps = 7, kCountCoarseReject = 8;
#ifdef VOXEL_COUNT
void countAdd(int slot, uint n) { atomicAdd(uFragCounters[uTerrainRole * 10 + slot], n); }
#define COUNT(slot) countAdd(slot, 1u)
#define REJECT(slot) { countAdd(slot, 1u); countAdd(kCountSteps, uint(gSteps)); \
                       if (slot == kCountLateReject) countAdd(kCountLateRejectSteps, uint(gSteps)); return; }
#define EMULATE_EARLY_Z() \
    if (uEmulateEarlyZ != 0 && floatBitsToUint(gl_FragCoord.z) <= imageLoad(uSoftDepth, ivec2(gl_FragCoord.xy)).r) REJECT(kCountEarlyZ)
void countWritten(float depth) {
    countAdd(kCountWritten, 1u);
    countAdd(kCountSteps, uint(gSteps));
    imageAtomicMax(uSoftDepth, ivec2(gl_FragCoord.xy), floatBitsToUint(depth));
}
#else
#define COUNT(slot)
#define REJECT(slot) discard
#define EMULATE_EARLY_Z()
#endif

// Scene buffers: direct light, ambient light (gets screen-space AO later), world normal.
layout(location = 0) out vec4 outDirect;
layout(location = 1) out vec4 outAmbient;
layout(location = 2) out vec4 outNormal;

// Classic per-corner voxel AO on the face we hit, bilinearly blended across the face.
float voxelAO(ivec3 cell, ivec3 n, vec3 hitLocal) {
    ivec3 du = n.x != 0 ? ivec3(0, 1, 0) : ivec3(1, 0, 0);
    ivec3 dv = n.z != 0 ? ivec3(0, 1, 0) : ivec3(0, 0, 1);
    if (n.y != 0) { du = ivec3(1, 0, 0); dv = ivec3(0, 0, 1); }
    ivec3 f = cell + n; // the empty layer in front of the face
    float s[3][3];
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i)
            s[i + 1][j + 1] = solidAt(f + du * i + dv * j) ? 1.0 : 0.0;
    vec4 corner; // (-,-) (+,-) (-,+) (+,+)
    for (int k = 0; k < 4; ++k) {
        int i = (k & 1) != 0 ? 2 : 0, j = (k & 2) != 0 ? 2 : 0;
        float a = s[i][1], b = s[1][j], c = s[i][j];
        corner[k] = (a + b > 1.5) ? 0.0 : (3.0 - (a + b + c)) / 3.0;
    }
    vec2 uv = vec2(dot(fract(hitLocal), vec3(du)), dot(fract(hitLocal), vec3(dv)));
    float ao = mix(mix(corner.x, corner.y, uv.x), mix(corner.z, corner.w, uv.x), uv.y);
    return mix(0.2, 1.0, ao);
}

// Surface direction from the 3x3x3 neighbourhood: points away from where the solid voxels are.
// On terrain this is the slope of the ground, so the 10 cm steps of a gentle hill are lit like the
// hill instead of showing as dark lines. Cells past the grid's sides repeat the edge voxel, so
// tiles placed side by side shade seamlessly; below the grid counts as solid, above as empty.
vec3 smoothNormal(ivec3 cell, vec3 faceN) {
    ivec3 hi = ivec3(uDims) - 1;
    vec3 g = vec3(0.0);
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                ivec3 c = cell + ivec3(x, y, z);
                bool solid;
                if (c.y < 0) solid = true;
                else if (c.y > hi.y) solid = false;
                else {
                    uint v = voxelAt(ivec3(clamp(c.x, 0, hi.x), c.y, clamp(c.z, 0, hi.z)));
                    solid = v != 0u && !isGlass(v);
                }
                if (solid) g -= vec3(x, y, z);
            }
    // Lean a little toward the face, so the result never points into the hit face.
    g += faceN * 2.0;
    return dot(g, g) > 1e-4 ? normalize(g) : faceN;
}

// Before the march, for terrain: true when whatever the ray hits inside the box would be thrown
// away anyway (the tests after the march below), so the march can be skipped. Exact, not a guess:
// far tiles: the whole segment [t0, t1] lies over loaded near tiles inside fadeRange.x (distance is
// convex, so its ends decide); near tiles: even the nearest point of the segment to the focus is
// faded more than this pixel's dither threshold.
bool terrainSegmentRejected(vec3 ro, vec3 rd, float t0, float t1) {
    vec3 a = (uModel * vec4(ro + rd * t0, 1.0)).xyz, b = (uModel * vec4(ro + rd * t1, 1.0)).xyz;
    if (uTerrainRole == 1) {
        vec2 ab = b.xz - a.xz;
        float s = clamp(dot(uFadeFocus - a.xz, ab) / max(dot(ab, ab), 1e-12), 0.0, 1.0);
        vec2 c = a.xz + ab * s;
        return terrainFade(vec3(c.x, 0.0, c.y)) > ditherNoise();
    }
    if (terrainDistance(a) >= uFadeRange.x || terrainDistance(b) >= uFadeRange.x) return false;
    ivec2 lo = ivec2(floor(min(a.xz, b.xz) / uTileSize)) - uMaskOrigin;
    ivec2 hi = ivec2(floor(max(a.xz, b.xz) / uTileSize)) - uMaskOrigin;
    if (any(lessThan(lo, ivec2(0))) || any(greaterThanEqual(hi, ivec2(uMaskSize)))) return false;
    if ((hi.x - lo.x + 1) * (hi.y - lo.y + 1) > 16) return false; // long segment: just march it
    for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x)
            if (texelFetch(uTileMask, ivec2(x, y), 0).r < 0.5) return false;
    return true;
}

void main() {
    COUNT(kCountFragments);
    vec3 ro = (uInvModel * vec4(uCameraPos, 1.0)).xyz;
    vec3 rd = safeDir(normalize(vLocalPos - ro));

    vec2 tb = intersectBox(ro, 1.0 / rd);
    if (tb.x > tb.y || tb.y < 0.0) REJECT(kCountMiss);
    float tStart = max(tb.x, 0.0);
    EMULATE_EARLY_Z();
    if (uCoarseDepth != 0) {
        float d = texelFetch(uCoarseDistance, ivec2(gl_FragCoord.xy * uCoarseScale), 0).r;
        tStart = max(tStart, d / uVoxelSize - 1.0);
        if (tStart > tb.y) REJECT(kCountCoarseReject);
    }
    if (uTerrainEarlyTest != 0 && uTerrainRole != 0 && terrainSegmentRejected(ro, rd, tStart, tb.y)) REJECT(kCountEarlyReject);

    int maxSteps = int(uDims.x + uDims.y + uDims.z) + 2;
    ivec3 cell; vec3 nLocal; float t;
    if (!march(ro, rd, tStart, tb.y, maxSteps, true, cell, nLocal, t)) REJECT(kCountMiss);
    if (nLocal == vec3(0.0)) nLocal = entryNormal(ro, rd);

    vec3 hitLocal = ro + rd * t;
    vec3 hitWorld = (uModel * vec4(hitLocal, 1.0)).xyz;
    vec4 clip = uViewProj * vec4(hitWorld, 1.0);
#ifndef VOXEL_COUNT
    gl_FragDepth = clip.z / clip.w; // reversed Z: 1 at the near plane, 0 far away
#endif
    if (uTerrainRole == 1 && terrainFade(hitWorld) > ditherNoise()) REJECT(kCountLateReject);
    if (uTerrainRole == 2 && hiddenUnderNearTerrain(hitWorld)) REJECT(kCountLateReject);
#ifdef VOXEL_COUNT
    countWritten(clip.z / clip.w);
    return;
#endif

    vec3 nFace = normalize(mat3(uModel) * nLocal);
    vec3 n = uSmoothNormals != 0 ? normalize(mat3(uModel) * smoothNormal(cell, nLocal)) : nFace;
    outNormal = vec4(n * 0.5 + 0.5, 1.0);
    if (uShowNormals != 0) {
        outDirect = vec4(n * 0.5 + 0.5, 1.0);
        outAmbient = vec4(0.0);
        return;
    }

    int pal = int(voxelAt(cell));
    vec3 albedo = texelFetch(uPalette, ivec2(pal, 0), 0).rgb;
    vec4 mat = texelFetch(uMaterials, ivec2(pal, 0), 0);
    float roughness = max(mat.r, 0.04), metallic = mat.g, emissive = mat.b * 10.0;
    bool glass = mat.a > 0.3;
    albedo *= 0.92 + 0.16 * cellHash(cell); // per-voxel variation, gives the "voxel" look

    float ndl = max(dot(n, uSunDir), 0.0);
    vec3 shadow = ndl > 0.0 ? sunShadow(hitWorld + nFace * (uVoxelSize * 0.25), nFace) : vec3(0.0);
    if (uSelfShadows != 0 && max(shadow.r, max(shadow.g, shadow.b)) > 0.0) {
        // Exact shadow ray toward the sun within this object (crisper than the shadow map).
        vec3 sunLocal = safeDir(normalize(mat3(uInvModel) * uSunDir));
        vec3 so = vec3(cell) + 0.5 + nLocal * 0.51;
        if (insideGrid(ivec3(floor(so)))) {
            vec2 sb = intersectBox(so, 1.0 / sunLocal);
            vec3 T = vec3(1.0);
            float st, sg;
            if (marchShadow(so, sunLocal, 0.0, sb.y, min(maxSteps, 256), T, st, sg)) shadow = vec3(0.0);
        }
    }

    float ao = uAmbientOcclusion != 0 && uSmoothNormals == 0 ? voxelAO(cell, ivec3(nLocal), hitLocal) : 1.0;

    vec3 direct, ambient;
    if (mat.a > 0.08 && mat.a < 0.3) {
        // Opaque far water (Material::WaterSurface): shaded like the see-through water's surface,
        // water fresnel (F0 0.02) and a flat surface, so it matches the near water it replaces.
        // The albedo stands for the light scattered back out of the water.
        albedo = texelFetch(uPalette, ivec2(pal, 0), 0).rgb;
        vec3 v = normalize(uCameraPos - hitWorld);
        vec3 nw = nFace.y > 0.5 ? vec3(0.0, 1.0, 0.0) : n;
        float F = 0.02 + 0.98 * pow(1.0 - max(dot(nw, v), 0.0), 5.0);
        vec3 h = normalize(v + uSunDir);
        float sunSpec = 400.0 / 25.13 * pow(max(dot(nw, h), 0.0), 392.0);
        direct = (1.0 - F) * albedo * uSunColor * max(dot(nw, uSunDir), 0.0) * shadow + F * sunSpec * uSunColor * shadow;
        ambient = (1.0 - F) * albedo * skyAmbient(nw) + F * skyColor(reflect(-v, nw)) * 0.6;
        outNormal.a = 0.5; // composite: no distance fog, like the see-through water's own light
    } else {
        shadeSurface(albedo, roughness, metallic, glass, n, hitWorld, shadow, ao, direct, ambient);
    }
    direct += albedo * emissive;

    vec3 tint = cascadeTint(hitWorld);
    outDirect = vec4(direct * tint, 1.0);
    outAmbient = vec4(ambient * tint, 1.0);
}
