#version 460 core
// Glass pass, drawn after the opaque scene. Finds the first glass voxel in front of the scene and
// outputs two things, blended over all glass objects:
//   outRadiance       light the glass adds (reflections, highlights), added on top
//   outTransmittance  how much of the scene behind shows through, multiplied in
//   outRefract        where the scene is seen through the glass after refraction
// The composite pass then computes scene * transmittance + radiance.
in vec3 vLocalPos;

#include "voxel_common.glsl"
#include "lighting.glsl"

uniform mat4 uViewProj;
uniform mat4 uModel;
uniform mat4 uInvModel;
uniform float uVoxelSize;
uniform sampler2D uSceneDepth;
uniform mat4 uInvViewProj;
uniform int uRefraction;

layout(location = 0) out vec4 outRadiance;
layout(location = 1) out vec4 outTransmittance;
layout(location = 2) out vec4 outRefract; // xy = where to read the scene, z = glass depth, w = 1 if used

const float kGlassIOR = 1.5;

// Follows a ray that has just entered glass at p (grid space) through the glass voxels, bending it
// with Snell's law where it leaves. Rays that hit a face too steeply reflect back inside (total
// internal reflection) and keep going, up to a few times. Multiplies T by the absorption along the
// way. Returns where the ray ends up and its direction; hitOpaque if it ran into an opaque voxel.
void traceThroughGlass(vec3 p, vec3 d, int maxSteps, inout vec3 T, out vec3 outP, out vec3 outD, out bool hitOpaque) {
    hitOpaque = false;
    for (int bounce = 0; bounce < 4; ++bounce) {
        d = safeDir(d);
        vec3 invD = 1.0 / d;
        ivec3 cell = clamp(ivec3(floor(p + d * 1e-3)), ivec3(0), ivec3(uDims) - 1);
        ivec3 stp = ivec3(sign(d));
        vec3 tDelta = abs(invD);
        vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - p) * invD;
        float t = 0.0;
        bool reflected = false;
        for (int i = 0; i < maxSteps; ++i) {
            int axis = (tMax.x < tMax.y && tMax.x < tMax.z) ? 0 : (tMax.y < tMax.z ? 1 : 2);
            float tExit = tMax[axis];
            uint v = voxelAt(cell);
            if (v != 0u && isGlass(v)) T *= pow(glassTransmittance(v), vec3(max(tExit - t, 0.0)));
            ivec3 next = cell;
            next[axis] += stp[axis];
            uint nv = insideGrid(next) ? voxelAt(next) : 0u;
            t = tExit;
            tMax[axis] += tDelta[axis];
            cell = next;
            if (nv != 0u && isGlass(nv)) continue;     // still inside glass

            vec3 exitP = p + d * t;
            if (nv != 0u) { outP = exitP; outD = d; hitOpaque = true; return; }
            vec3 nOut = vec3(0.0);
            nOut[axis] = -float(stp[axis]);              // face normal, against the ray
            vec3 r = refract(d, nOut, kGlassIOR);        // glass -> air
            if (dot(r, r) > 0.0) { outP = exitP; outD = r; return; }
            d = reflect(d, nOut);                         // total internal reflection
            p = exitP;
            reflected = true;
            break;
        }
        if (!reflected) break;
    }
    outP = p;
    outD = d;
}

void main() {
    vec3 ro = (uInvModel * vec4(uCameraPos, 1.0)).xyz;
    vec3 rd = safeDir(normalize(vLocalPos - ro));
    vec2 tb = intersectBox(ro, 1.0 / rd);
    if (tb.x > tb.y || tb.y < 0.0) discard;

    int maxSteps = int(uDims.x + uDims.y + uDims.z) + 2;
    ivec3 cell; vec3 nLocal; float t;
    if (!march(ro, rd, max(tb.x, 0.0), tb.y, maxSteps, false, cell, nLocal, t)) discard;
    uint pal = voxelAt(cell);
    if (!isGlass(pal)) discard; // an opaque voxel of this object is in front
    if (nLocal == vec3(0.0)) nLocal = entryNormal(ro, rd);

    vec3 hitWorld = (uModel * vec4(ro + rd * t, 1.0)).xyz;
    vec4 clip = uViewProj * vec4(hitWorld, 1.0);
    float depth = clip.z / clip.w; // reversed Z: bigger is nearer
    if (depth <= texelFetch(uSceneDepth, ivec2(gl_FragCoord.xy), 0).r) discard; // behind other geometry

    vec3 T = vec3(1.0);
    outRefract = vec4(0.0);
    if (uRefraction != 0) {
        // Bend the ray into the glass, follow it out, and find where it meets the scene behind.
        vec3 hitLocal = ro + rd * t;
        vec3 inDir = refract(rd, nLocal, 1.0 / kGlassIOR);
        vec3 exitLocal, exitDir;
        bool hitOpaque;
        traceThroughGlass(hitLocal, inDir, maxSteps, T, exitLocal, exitDir, hitOpaque);
        vec3 exitWorld = (uModel * vec4(exitLocal, 1.0)).xyz;
        vec3 target = exitWorld;
        if (!hitOpaque) {
            // Distance to the scene straight behind this pixel is a good guess for how far the
            // bent ray travels before it hits something.
            float sceneDepth = texelFetch(uSceneDepth, ivec2(gl_FragCoord.xy), 0).r;
            vec4 sw = uInvViewProj * vec4(clip.xy / clip.w, sceneDepth, 1.0);
            float dist = sceneDepth <= 0.0 ? 100.0 : length(sw.xyz / sw.w - exitWorld);
            target = exitWorld + normalize(mat3(uModel) * exitDir) * dist;
        }
        vec4 tc = uViewProj * vec4(target, 1.0);
        if (tc.w > 0.0) outRefract = vec4(tc.xy / tc.w * 0.5 + 0.5, depth, 1.0);
    } else {
        // Colored absorption along the whole straight path through this object's glass.
        float tOpaque, tGlass;
        marchShadow(ro, rd, t, tb.y, maxSteps, T, tOpaque, tGlass);
    }

    vec3 n = normalize(mat3(uModel) * nLocal);
    vec3 v = normalize(uCameraPos - hitWorld);
    vec3 albedo = texelFetch(uPalette, ivec2(int(pal), 0), 0).rgb;
    float roughness = max(texelFetch(uMaterials, ivec2(int(pal), 0), 0).r, 0.04);
    // At least 1: roughness 1 gave 0, and pow(0, 0) is NaN on some GPUs (black pixels on NVIDIA).
    float shininess = clamp(2.0 / (roughness * roughness * roughness * roughness) - 2.0, 1.0, 2048.0);

    // Fresnel: glass reflects ~4% head-on and nearly everything at grazing angles.
    // (0.08 head-on instead of the physical 0.04, so windows read as glass at a glance.)
    float F = 0.08 + 0.92 * pow(1.0 - max(dot(n, v), 0.0), 5.0);

    float ndl = max(dot(n, uSunDir), 0.0);
    vec3 shadow = ndl > 0.0 ? sunShadow(hitWorld + n * (uVoxelSize * 0.25), n) : vec3(0.0);
    vec3 h = normalize(v + uSunDir);
    float spec = (shininess + 8.0) / 25.13 * pow(max(dot(n, h), 0.0), shininess);

    vec3 radiance = F * skyColor(reflect(-v, n));               // sky reflection
    radiance += F * spec * uSunColor * ndl * shadow;             // sun highlight
    vec3 haze = albedo * 0.04;                                   // a little scattering in the glass
    radiance += haze * (uSunColor * ndl * shadow + skyAmbient(n));
    radiance += pointLighting(hitWorld, n, v, haze, vec3(0.04), shininess);

    vec3 tint = cascadeTint(hitWorld);
    outRadiance = vec4(radiance * tint, 1.0);
    outTransmittance = vec4(T * (1.0 - F), 1.0);
}
