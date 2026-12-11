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
#include "surface.glsl"

uniform mat4 uViewProj;
uniform mat4 uModel;
uniform mat4 uInvModel;
uniform sampler2D uSceneDepth;
uniform int uTerrainRole; // 0 not terrain, 1 near tile, 2 far tile: same near/far blend as voxel.frag
uniform float uGlassTop = -1.0; // no see-through voxel at or above this grid row (< 0: unknown)
uniform mat4 uInvViewProj;
uniform int uRefraction;

layout(location = 0) out vec4 outRadiance;
layout(location = 1) out vec4 outTransmittance;
layout(location = 2) out vec4 outRefract; // xy = where to read the scene, z = glass depth, w = 1 if used
layout(location = 3) out float outGlassDepth; // reversed Z; blended with MAX, so the nearest glass wins

const float kGlassIOR = 1.5, kWaterIOR = 1.33;

// Waves: whether a water cell is above the wave surface (then the ray passes through it). The
// stored surface is the crest; troughs go down to 2 * amplitude below it. Waves fade out with
// distance (kWaveFar), where they'd be a voxel or less and only cost. The surface is worked out
// once per column the ray crosses (cached), starting from the tile's highest surface (uGlassTop),
// which is where most columns end (flat sea).
const vec2 kWaveFar = vec2(40.0, 120.0); // full waves before x m from the camera, none after y
ivec2 gCol = ivec2(-1 << 30);
float gColSurface = 1e9; // grid row of this column's wave surface (cells above it are cut)
float gWave = 0.0;
bool waveCut(ivec3 cell, uint v) {
    if (uWaves.x <= 0.0 || !isWater(v)) return false;
    if (cell.xz != gCol) {
        gCol = cell.xz;
        gColSurface = 1e9;
        float strength = texelFetch(uPalette, ivec2(int(v), 0), 0).a;
        vec3 w = (uModel * vec4(vec3(cell) + 0.5, 1.0)).xyz;
        float fade = 1.0 - smoothstep(kWaveFar.x, kWaveFar.y, distance(w, uCameraPos));
        float dropMax = 2.0 * uWaves.x * strength * fade / uVoxelSize; // rows
        if (dropMax >= 0.5) {
            int rows = int(ceil(dropMax));
            // Top of the column's water: first non-water row going up, from the tile's top surface
            // when that's where it ends, else searched up from this cell.
            int top = -1;
            int gt = int(uGlassTop);
            if (uGlassTop >= 0.0 && gt > 0 && isWater(voxelAt(ivec3(cell.x, gt - 1, cell.z))) &&
                (gt >= int(uDims.y) || !isWater(voxelAt(ivec3(cell.x, gt, cell.z))))) top = gt;
            else
                for (int k = 1; k <= rows + 1; ++k) {
                    ivec3 c = cell + ivec3(0, k, 0);
                    if (!insideGrid(c) || !isWater(voxelAt(c))) { top = cell.y + k; break; }
                }
            if (top >= 0) {
                gWave = waveHeight(w.xz);
                gColSurface = float(top) - (1.0 - gWave) * 0.5 * dropMax; // crest: top, trough: top - dropMax
            }
        }
    }
    return float(cell.y) + 0.5 > gColSurface;
}

// Follows a ray that has just entered glass at p (grid space) through the glass voxels, bending it
// with Snell's law where it leaves. Rays that hit a face too steeply reflect back inside (total
// internal reflection) and keep going, up to a few times. Multiplies T by the absorption along the
// way. Returns where the ray ends up and its direction; hitOpaque if it ran into an opaque voxel.
void traceThroughGlass(vec3 p, vec3 d, int maxSteps, float ior, inout vec3 T, out vec3 outP, out vec3 outD, out bool hitOpaque) {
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
            if (v != 0u && isGlass(v)) T *= seeThroughTransmittance(v, tExit - t);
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
            vec3 r = refract(d, nOut, ior);              // glass -> air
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

    // Above the highest see-through voxel there is nothing to find: start the ray where it comes
    // down to that height (terrain water: its surface). Opaque voxels skipped that way are in the
    // scene depth already, so the depth test below still hides what they cover.
    float tStart = max(tb.x, 0.0);
    bool jumped = false;
    if (uGlassTop >= 0.0 && ro.y + rd.y * tStart > uGlassTop) {
        if (rd.y >= 0.0) discard;
        tStart = (uGlassTop - ro.y) / rd.y;
        if (tStart > tb.y) discard;
        jumped = true;
    }

    // Whole rest of the box behind the scene (water under the ground, glass behind a wall): nothing to march.
    {
        vec4 e = uViewProj * (uModel * vec4(ro + rd * tStart, 1.0));
        if (e.w > 0.0 && e.z / e.w < texelFetch(uSceneDepth, ivec2(gl_FragCoord.xy), 0).r) discard;
    }

    int maxSteps = int(uDims.x + uDims.y + uDims.z) + 2;
    ivec3 cell; vec3 nLocal; float t;
    if (!march(ro, rd, tStart, tb.y, maxSteps, false, cell, nLocal, t)) discard;
    // Far tiles under loaded near tiles are thrown away below anyway: before the wave walk.
    if (uTerrainRole == 2 && hiddenUnderNearTerrain((uModel * vec4(ro + rd * t, 1.0)).xyz)) discard;
    // Waves: water above the wave surface isn't there. Walk on through it (a lean DDA of its own)
    // to the first cell that is: water under the surface (the hit), an opaque voxel (the scene
    // already shows it: discard) or empty space (march on from there). Inside one body of water
    // the surface is the tile's top (uGlassTop) lowered by the wave, and the wave strength and
    // distance fade are those of the first cell, so each column costs one wave evaluation.
    for (int pass = 0; pass < 3 && uWaves.x > 0.0; ++pass) {
        uint wpal = voxelAt(cell);
        if (!waveCut(cell, wpal)) break;
        float strength = texelFetch(uPalette, ivec2(int(wpal), 0), 0).a;
        vec3 w0 = (uModel * vec4(ro + rd * t, 1.0)).xyz;
        float drop = 2.0 * uWaves.x * strength * (1.0 - smoothstep(kWaveFar.x, kWaveFar.y, distance(w0, uCameraPos))) / uVoxelSize;
        float top = uGlassTop >= 0.0 ? uGlassTop : gColSurface + drop; // gColSurface: from waveCut
        vec3 invD = 1.0 / rd;
        ivec3 stp = ivec3(sign(rd));
        vec3 tDelta = abs(invD);
        vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - ro) * invD;
        // World position of a cell center is linear in the cell: precompute the x, z mapping.
        vec2 xz0 = (uModel * vec4(0.5, 0.5, 0.5, 1.0)).xz;
        vec2 xzX = (uModel * vec4(1.0, 0.0, 0.0, 0.0)).xz, xzZ = (uModel * vec4(0.0, 0.0, 1.0, 0.0)).xz;
        ivec2 col = cell.xz;
        float surf = top - (1.0 - gWave) * 0.5 * drop;
        bool resume = false, hit = false;
        vec3 stepN = vec3(0.0);
        for (int i = 0; i < 768; ++i) {
            if (tMax.x < tMax.y && tMax.x < tMax.z) {
                t = tMax.x; tMax.x += tDelta.x; cell.x += stp.x; stepN = vec3(-float(stp.x), 0.0, 0.0);
            } else if (tMax.y < tMax.z) {
                t = tMax.y; tMax.y += tDelta.y; cell.y += stp.y; stepN = vec3(0.0, -float(stp.y), 0.0);
            } else {
                t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; stepN = vec3(0.0, 0.0, -float(stp.z));
            }
            if (t > tb.y || !insideGrid(cell)) discard;
            uint v = voxelAt(cell);
            if (v == 0u) { resume = true; break; }
            if (v != wpal && !isWater(v)) discard; // opaque (or glass) in front of the surface
            if (cell.x != col.x || cell.z != col.y) {
                col = cell.xz;
                gWave = waveHeight(xz0 + float(cell.x) * xzX + float(cell.z) * xzZ);
                surf = top - (1.0 - gWave) * 0.5 * drop;
            }
            if (float(cell.y) + 0.5 <= surf) { hit = true; nLocal = stepN; break; }
        }
        if (hit) break;
        if (!resume) discard;
        if (!march(ro, rd, t, tb.y, maxSteps, false, cell, nLocal, t)) discard;
    }
    uint pal = voxelAt(cell);
    if (!isGlass(pal)) discard; // an opaque voxel of this object is in front
    if (nLocal == vec3(0.0)) nLocal = jumped ? vec3(0.0, 1.0, 0.0) : entryNormal(ro, rd);
    bool water = isWater(pal);
    // Water fills whole terrain tiles side by side: a ray that enters this tile's water through the
    // side or bottom of the box (or starts in it) comes from the water of the tile next to it, so
    // there is no surface here, only more water to look through.
    bool continued = water && !jumped && nLocal.y < 0.5 && t <= max(tb.x, 0.0) + 1e-3;

    vec3 hitWorld = (uModel * vec4(ro + rd * t, 1.0)).xyz;
    if (uTerrainRole == 1 && terrainFade(hitWorld) > ditherNoise()) discard;
    if (uTerrainRole == 2 && hiddenUnderNearTerrain(hitWorld)) discard;
    vec4 clip = uViewProj * vec4(hitWorld, 1.0);
    float depth = clip.z / clip.w; // reversed Z: bigger is nearer
    if (depth <= texelFetch(uSceneDepth, ivec2(gl_FragCoord.xy), 0).r) discard; // behind other geometry

    vec3 T = vec3(1.0);
    outRefract = vec4(0.0);
    outGlassDepth = depth;
    if (water) {
        // Water is lit and absorbs all the way from its surface to the ground seen behind it (the
        // scene depth), in this one fragment: the water of the tiles that ray goes on through adds
        // nothing (it would show their edges), and the view is bent at the surface by as far as
        // that ground is.
        if (continued) discard;
        float sceneDepth = texelFetch(uSceneDepth, ivec2(gl_FragCoord.xy), 0).r;
        vec4 sw = uInvViewProj * vec4(clip.xy / clip.w, sceneDepth, 1.0);
        float through = sceneDepth <= 0.0 ? 1e4 : length(sw.xyz / sw.w - hitWorld);
        T = exp(-kWaterExtinction * min(through, 1e4));
        if (uRefraction != 0) {
            float dist = min(through, 50.0);
            vec3 dWorld = normalize(mat3(uModel) * rd), nWorld = normalize(mat3(uModel) * nLocal);
            vec3 bent = refract(dWorld, nWorld, 1.0 / kWaterIOR);
            vec4 tc = uViewProj * vec4(hitWorld + bent * dist, 1.0);
            vec2 uv = tc.xy / tc.w * 0.5 + 0.5;
            // Only where the bent view still lands on screen.
            if (tc.w > 0.0 && all(greaterThan(uv, vec2(0.002))) && all(lessThan(uv, vec2(0.998)))) outRefract = vec4(uv, depth, 1.0);
        }
    } else if (uRefraction != 0 && uTerrainRole != 2) {
        // Bend the ray into the glass, follow it out, and find where it meets the scene behind.
        vec3 hitLocal = ro + rd * t;
        float ior = water ? kWaterIOR : kGlassIOR;
        vec3 inDir = refract(rd, nLocal, 1.0 / ior);
        vec3 exitLocal, exitDir;
        bool hitOpaque;
        traceThroughGlass(hitLocal, inDir, maxSteps, ior, T, exitLocal, exitDir, hitOpaque);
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
    // The sides of wave steps: light them mostly like the surface (a voxel step in a wave, not a
    // wall), a little darker so the steps still read.
    float sideShade = 1.0;
    if (water && abs(nLocal.y) < 0.5 && !continued) { n = normalize(mix(n, vec3(0.0, 1.0, 0.0), 0.5)); sideShade = 0.72; }
    // Wave troughs a little darker than crests (more water under the light), so the voxel
    // terraces read as waves even where only their tops show.
    if (water && uWaves.x > 0.0 && !continued) {
        vec2 xzc = (uModel * vec4(vec3(cell) + 0.5, 1.0)).xz;
        float strength = texelFetch(uPalette, ivec2(int(pal), 0), 0).a;
        sideShade *= mix(1.0, 0.8 + 0.25 * (waveHeight(xzc) * 0.5 + 0.5), strength * (1.0 - smoothstep(kWaveFar.x, kWaveFar.y, distance(hitWorld, uCameraPos))));
    }
    vec3 v = normalize(uCameraPos - hitWorld);
    vec3 albedo = texelFetch(uPalette, ivec2(int(pal), 0), 0).rgb;
    float roughness = max(texelFetch(uMaterials, ivec2(int(pal), 0), 0).r, 0.04);
    // At least 1: roughness 1 gave 0, and pow(0, 0) is NaN on some GPUs (black pixels on NVIDIA).
    float shininess = clamp(2.0 / (roughness * roughness * roughness * roughness) - 2.0, 1.0, 2048.0);

    // Fresnel: glass reflects ~4% head-on and nearly everything at grazing angles.
    // (0.08 head-on instead of the physical 0.04, so windows read as glass at a glance.)
    float F = 0.08 + 0.92 * pow(1.0 - max(dot(n, v), 0.0), 5.0);
    if (water) F = continued ? 0.0 : 0.02 + 0.98 * pow(1.0 - max(dot(n, v), 0.0), 5.0);

    float ndl = max(dot(n, uSunDir), 0.0);
    vec3 shadow = ndl > 0.0 ? sunShadow(hitWorld + n * (uVoxelSize * 0.25), n) : vec3(0.0);
    vec3 h = normalize(v + uSunDir);
    float spec = (shininess + 8.0) / 25.13 * pow(max(dot(n, h), 0.0), shininess);

    vec3 radiance = F * skyColor(reflect(-v, n));               // sky reflection
    radiance += F * spec * uSunColor * ndl * shadow;             // sun highlight
    if (water) {
        // Light scattered back out of the water: what it absorbed, in the water's color. Shallow
        // water shows the ground under it, deep water its own color.
        if (continued) radiance = vec3(0.0);
        vec3 up = vec3(0.0, 1.0, 0.0);
        float sun = max(uSunDir.y, 0.0);
        vec3 lit = uSunColor * sun * 0.6 * (continued ? vec3(1.0) : shadow) + skyAmbient(up);
        radiance += (1.0 - F) * (vec3(1.0) - T) * albedo * lit;
        // Foam: whole white voxels on the wave crests, more of them the higher the crest.
        float strength = texelFetch(uPalette, ivec2(int(pal), 0), 0).a;
        if (uWaves.x > 0.0 && uWaves.w > 0.0 && strength > 0.0 && !continued) {
            vec2 xz = (uModel * vec4(vec3(cell) + 0.5, 1.0)).xz;
            float crest = waveHeight(xz);
            // Far away (waves faded out) only the biggest crests keep a few white voxels.
            float far = smoothstep(kWaveFar.x, kWaveFar.y * 2.0, distance(hitWorld, uCameraPos));
            float foam = smoothstep(1.0 - 0.45 * uWaves.w, 1.0, crest) * strength * (1.0 - 0.7 * far);
            if (hash(cell + ivec3(int(floor(uWaveTime * 0.7)))) < foam) {
                vec3 white = vec3(0.85) * (uSunColor * max(dot(n, uSunDir), 0.0) * shadow + skyAmbient(n));
                radiance = mix(radiance, white, 0.9);
                T *= 0.1;
            }
        }
    } else {
        vec3 haze = albedo * 0.04;                               // a little scattering in the glass
        radiance += haze * (uSunColor * ndl * shadow + skyAmbient(n));
        radiance += pointLighting(hitWorld, n, v, haze, vec3(0.04), shininess);
    }

    vec3 tint = cascadeTint(hitWorld) * sideShade;
    outRadiance = vec4(radiance * tint, 1.0);
    outTransmittance = vec4(T * (1.0 - F), 1.0);
}
