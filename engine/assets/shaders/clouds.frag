#version 460 core
// Cloud raymarch, at low resolution. For each cloud layer the ray crosses (nearest first), walks its
// voxel grid cell by cell (DDA, exact voxel boundaries, so the clouds are blocky), jumping over empty
// 8x8x8 bricks, from the camera up to the scene depth, integrating light and transmittance.
// The ray is split at the nearest glass (if any is in front of the scene): the clouds behind it and
// those in front come out separately, so the composite can put the glass between them.
// Out: back / front: rgb = in-scattered light (HDR, premultiplied), a = transmittance; the scene
// distance this pixel used, for the depth-aware upsample; and the total transmittance.
in vec2 vNdc;

#include "lighting.glsl"
#include "clouds_common.glsl"

const int kLayers = 4;
uniform sampler2D uSceneDepth; // reversed Z
uniform sampler2D uGlassDepth; // nearest glass, reversed Z, 0 = none (full resolution)
uniform int uDiv;              // full-resolution pixels per low-resolution pixel (each axis)
// Per layer: density (r8, texelFetch), light (rg16f, linear; repeats in x/z for tiled layers), bricks (r8).
uniform sampler3D uDensity0, uDensity1, uDensity2, uDensity3;
uniform sampler3D uLight0, uLight1, uLight2, uLight3;
uniform sampler3D uBricks0, uBricks1, uBricks2, uBricks3;
uniform vec3 uLayerOrigin[kLayers]; // world position of the grid's (0, 0, 0) corner
uniform float uLayerVoxel[kLayers];
uniform float uLayerSigma[kLayers]; // extinction per meter in a full voxel
uniform int uLayerY[kLayers];       // grid height in voxels
uniform int uLayerXZ[kLayers];      // grid width in voxels
uniform int uLayerTiled[kLayers];   // 1 = repeats in x/z, 0 = one box (the storm)
uniform int uLayerOn[kLayers];
uniform mat4 uInvViewProj; // camera-relative: view without the translation, so rays stay precise far from the origin
uniform float uMaxDist;
uniform float uAmbient;
uniform float uSilver;
uniform int uFaceShading;

layout(location = 0) out vec4 outBack;
layout(location = 1) out float outDist;
layout(location = 2) out vec4 outFront;
layout(location = 3) out float outTransmittance;

float fetchDensity(int l, ivec3 c) {
    switch (l) {
    case 0: return texelFetch(uDensity0, c, 0).r;
    case 1: return texelFetch(uDensity1, c, 0).r;
    case 2: return texelFetch(uDensity2, c, 0).r;
    default: return texelFetch(uDensity3, c, 0).r;
    }
}
float fetchBrick(int l, ivec3 b) {
    switch (l) {
    case 0: return texelFetch(uBricks0, b, 0).r;
    case 1: return texelFetch(uBricks1, b, 0).r;
    case 2: return texelFetch(uBricks2, b, 0).r;
    default: return texelFetch(uBricks3, b, 0).r;
    }
}
vec2 sampleLight(int l, vec3 uvw) {
    switch (l) {
    case 0: return textureLod(uLight0, uvw, 0.0).rg;
    case 1: return textureLod(uLight1, uvw, 0.0).rg;
    case 2: return textureLod(uLight2, uvw, 0.0).rg;
    default: return textureLod(uLight3, uvw, 0.0).rg;
    }
}

float hg(float c, float g) { // Henyey-Greenstein, normalized so isotropic = 1
    float g2 = g * g;
    return (1.0 - g2) / pow(1.0 + g2 - 2.0 * g * c, 1.5);
}

// Ray against the layer's slab (or box, for an untiled layer), clipped to [0, tMax].
// Returns (enter, exit); enter >= exit = missed.
vec2 slab(int l, vec3 ro, vec3 rd, float tMax) {
    if (uLayerOn[l] == 0) return vec2(1.0, 0.0);
    vec3 lo = uLayerOrigin[l];
    vec3 hi = lo + vec3(uLayerXZ[l], uLayerY[l], uLayerXZ[l]) * uLayerVoxel[l];
    if (uLayerTiled[l] != 0) { lo.xz = vec2(-1e30); hi.xz = vec2(1e30); }
    vec3 inv = 1.0 / mix(rd, vec3(1e-8), equal(rd, vec3(0.0)));
    vec3 a = (lo - ro) * inv, b = (hi - ro) * inv;
    vec3 tmin = min(a, b), tmax = max(a, b);
    float enter = max(max(tmin.x, tmin.y), max(tmin.z, 0.0));
    float exit = min(min(tmax.x, tmax.y), min(tmax.z, tMax));
    return vec2(enter, exit);
}

vec3 gSunDir;
float gPhase;
vec3 gAmbTop, gAmbBottom;

void marchLayer(int l, vec3 ro, vec3 rd, vec2 span, inout float T, inout vec3 light, inout float firstHit) {
    vec3 o = uLayerOrigin[l];
    float vs = uLayerVoxel[l];
    float sigmaL = uLayerSigma[l];
    int ny = uLayerY[l];
    int nxz = uLayerXZ[l];
    bool tiled = uLayerTiled[l] != 0;
    vec3 dims = vec3(nxz, ny, nxz);
    float tB = span.y;
    ivec3 stepDir = ivec3(sign(rd));
    vec3 rdSafe = mix(rd, vec3(1e-8), equal(rd, vec3(0.0)));
    vec3 inv = 1.0 / rdSafe;
    vec3 tDelta = vs * abs(inv);
    float fadeStart = uMaxDist * 0.5;

    float t = span.x;
    ivec3 cell;
    vec3 tNext;
    int lastAxis = -1;
    bool prevEmpty = true;
    float faceEntry = -1e30, faceSun = 1.0, faceAmb = 1.0; // the face the ray last came in through
    bool setup = true;
    for (int i = 0; i < 320; ++i) {
        if (setup) { // (re)start the DDA at t
            vec3 g = (ro + rd * (t + 0.01 * vs) - o) / vs;
            cell = ivec3(floor(g));
            cell.y = clamp(cell.y, 0, ny - 1);
            vec3 boundary = vec3(cell) + max(vec3(stepDir), vec3(0.0));
            tNext = t + (boundary - (ro + rd * t - o) / vs) * vs * inv;
            tNext = mix(tNext, vec3(1e30), equal(stepDir, ivec3(0)));
            setup = false;
        }
        if (!tiled && (cell.x < 0 || cell.z < 0 || cell.x >= nxz || cell.z >= nxz)) break;
        ivec3 wc = tiled ? wrapCell(cell) : cell;
        if (fetchBrick(l, wc / kCloudBrick) == 0.0) {
            // Empty brick: jump to where the ray leaves it.
            ivec3 bmin = (cell >> 3) << 3; // floor to the brick (arithmetic shift floors negatives)
            vec3 exitPlane = vec3(bmin) + mix(vec3(0.0), vec3(kCloudBrick), greaterThan(rd, vec3(0.0)));
            vec3 tp = (exitPlane * vs + o - ro) * inv;
            tp = mix(tp, vec3(1e30), equal(stepDir, ivec3(0)));
            int axis = tp.x <= tp.y ? (tp.x <= tp.z ? 0 : 2) : (tp.y <= tp.z ? 1 : 2);
            float tb = tp[axis];
            if (tb >= tB) break;
            t = tb;
            lastAxis = axis;
            prevEmpty = true;
            setup = true;
            continue;
        }

        float tExit = min(min(tNext.x, tNext.y), tNext.z);
        float tEnd = min(tExit, tB);
        float seg = tEnd - t;
        float d = fetchDensity(l, wc);
        if (d > 0.0 && seg > 0.0) {
            float fade = 1.0 - smoothstep(fadeStart, uMaxDist, t);
            float sigma = d * sigmaL * fade;
            vec3 gm = (ro + rd * (t + 0.5 * seg) - o) / vs;
            vec2 L = sampleLight(l, gm / dims);
            float tauSun = L.r * sigmaL * vs;
            float tauUp = L.g * sigmaL * vs;
            // Sunlight with a cheap multiple-scattering approximation (3 octaves, each one
            // less extinct and less directional).
            float sunT = exp(-tauSun) * gPhase + 0.6 * exp(-tauSun * 0.25) * mix(1.0, gPhase, 0.3)
                       + 0.25 * exp(-tauSun * 0.12);
            if (uFaceShading != 0 && prevEmpty && lastAxis >= 0) {
                // The ray came in through a voxel face: light it like a surface so the blocks read.
                vec3 n = vec3(0.0);
                n[lastAxis] = -float(stepDir[lastAxis]);
                faceEntry = t;
                faceSun = mix(0.7, 1.2, clamp(dot(n, gSunDir) * 0.5 + 0.5, 0.0, 1.0));
                faceAmb = 0.92 + 0.1 * n.y;
            }
            // The face look covers the first voxel's depth of path after the entry, whichever
            // cells that crosses. Tied to one cell, rays grazing a cell's edge would skip it and
            // every voxel would show a bright outline.
            float fw = clamp((faceEntry + vs - t) / max(seg, 1e-4), 0.0, 1.0);
            float face = mix(1.0, faceSun, fw), faceUp = mix(1.0, faceAmb, fw);
            vec3 amb = mix(gAmbBottom, gAmbTop, clamp(gm.y / float(ny), 0.0, 1.0)) * mix(0.35, 1.0, exp(-tauUp * 0.1)) * faceUp;
            vec3 S = uSunColor * sunT * face + amb * uAmbient;
            float segT = exp(-sigma * seg);
            light += T * S * (1.0 - segT);
            T *= segT;
            if (firstHit < 0.0) firstHit = t;
            prevEmpty = false;
            if (T < 0.01) { T = 0.0; return; }
        } else {
            prevEmpty = true;
        }
        if (tExit >= tB) break;
        int axis = tNext.x <= tNext.y ? (tNext.x <= tNext.z ? 0 : 2) : (tNext.y <= tNext.z ? 1 : 2);
        cell[axis] += stepDir[axis];
        tNext[axis] += tDelta[axis];
        lastAxis = axis;
        t = tExit;
        if (cell.y < 0 || cell.y >= ny) break;
    }
}

// Clouds along the ray between t0 and t1: rgb = light (premultiplied), a = transmittance.
vec4 marchClouds(vec3 ro, vec3 rd, float t0, float t1) {
    // Layers in the order the ray meets them.
    vec2 span[kLayers];
    int order[kLayers];
    for (int l = 0; l < kLayers; ++l) {
        span[l] = slab(l, ro, rd, t1);
        span[l].x = max(span[l].x, t0);
        order[l] = l;
    }
    for (int a = 1; a < kLayers; ++a)
        for (int b = a; b > 0 && span[order[b]].x < span[order[b - 1]].x; --b) {
            int tmp = order[b]; order[b] = order[b - 1]; order[b - 1] = tmp;
        }

    float T = 1.0;
    vec3 light = vec3(0.0);
    float firstHit = -1.0;
    for (int k = 0; k < kLayers && T > 0.0; ++k) {
        int l = order[k];
        if (span[l].x < span[l].y) marchLayer(l, ro, rd, span[l], T, light, firstHit);
    }

    if (T < 0.999) {
        // Aerial perspective: fog the clouds' average color at the first hit.
        vec3 c = light / (1.0 - T);
        c = applyFog(c, ro + rd * firstHit);
        light = c * (1.0 - T);
    }
    return vec4(light, T);
}

void main() {
    vec2 uv = vNdc * 0.5 + 0.5;
    vec4 np = uInvViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 ro = uCameraPos;
    vec3 rd = normalize(np.xyz / np.w); // uInvViewProj is camera-relative (no translation)

    float depth = textureLod(uSceneDepth, uv, 0.0).r;
    float sceneDist = 1e6;
    if (depth > 0.0) {
        vec4 w = uInvViewProj * vec4(vNdc, depth, 1.0);
        sceneDist = length(w.xyz / w.w);
    }
    outDist = sceneDist;
    float tMax = min(sceneDist, uMaxDist);

    gSunDir = normalize(uSunDir);
    float cosSun = dot(rd, gSunDir);
    // Forward scattering lobe for the silver lining, plus a weak back lobe.
    gPhase = mix(1.0, 0.75 * hg(cosSun, 0.75) + 0.25 * hg(cosSun, -0.2), uSilver);
    gAmbTop = mix(uHorizonColor, uSkyColor, 0.6) * 0.9;
    gAmbBottom = uHorizonColor * 0.35 + uGroundColor;

    // Nearest glass among the full-resolution pixels this one covers (pixels without glass don't
    // care where the split is: with no glass between, back + front = the whole ray).
    float glassDist = -1.0;
    float gd = 0.0;
    ivec2 base = ivec2(gl_FragCoord.xy) * uDiv;
    ivec2 full = textureSize(uGlassDepth, 0) - 1;
    for (int y = 0; y < uDiv; ++y)
        for (int x = 0; x < uDiv; ++x) gd = max(gd, texelFetch(uGlassDepth, min(base + ivec2(x, y), full), 0).r);
    if (gd > 0.0) {
        vec4 w = uInvViewProj * vec4(vNdc, gd, 1.0);
        glassDist = min(length(w.xyz / w.w), tMax);
    }

    vec4 front = vec4(0.0, 0.0, 0.0, 1.0), back = front;
    if (glassDist > 0.0) front = marchClouds(ro, rd, 0.0, glassDist);
    back = marchClouds(ro, rd, max(glassDist, 0.0), tMax);
    outBack = back;
    outFront = front;
    outTransmittance = back.a * front.a;
}
