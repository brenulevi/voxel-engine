// Shared lighting: sun shadow map, sky ambient, fog and tone mapping.
const int kCascades = 4;
uniform sampler2DArrayShadow uShadowMap;
uniform sampler2DArray uShadowTint; // color of sunlight after passing through glass
uniform mat4 uLightViewProj[kCascades];
uniform vec4 uCascadeSplits;     // far view distance of each cascade
uniform vec4 uCascadeTexelWorld; // world size of one shadow texel in each cascade
uniform int uShadowsEnabled;
uniform int uShowCascades;
uniform vec2 uShadowTexel;   // 1 / shadow map size
uniform vec3 uSunDir;        // toward the sun
uniform vec3 uSunColor;
uniform vec3 uSkyColor;      // zenith
uniform vec3 uHorizonColor;
uniform vec3 uGroundColor;   // light bounced up from the ground
uniform vec3 uCameraPos;
uniform vec3 uCameraForward;
uniform float uFogDensity;  // per meter at y = 0
uniform float uFogFalloff;  // density thins by e every 1 / uFogFalloff meters up
uniform float uExposure;

int cascadeIndex(vec3 worldPos) {
    float d = dot(worldPos - uCameraPos, uCameraForward);
    for (int i = 0; i < kCascades; ++i)
        if (d < uCascadeSplits[i]) return i;
    return kCascades;
}

vec3 shadowInCascade(int c, vec3 worldPos, vec3 n) {
    // Normal offset scaled to the cascade's texel size kills acne without peter-panning.
    vec3 p = worldPos + n * (uCascadeTexelWorld[c] * 1.5);
    vec4 lc = uLightViewProj[c] * vec4(p, 1.0);
    vec3 q = lc.xyz / lc.w * 0.5 + 0.5;
    if (any(lessThan(q.xy, vec2(0.0))) || any(greaterThan(q.xy, vec2(1.0)))) return vec3(1.0);
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            sum += texture(uShadowMap, vec4(q.xy + vec2(x, y) * uShadowTexel, float(c), q.z - 0.0002));
    return sum / 9.0 * texture(uShadowTint, vec3(q.xy, float(c))).rgb;
}

#include "cloud_shadow.glsl"

// Sunlight reaching worldPos through the shadow cascades (see sunShadow).
vec3 sunShadowCascades(vec3 worldPos, vec3 n) {
    if (uShadowsEnabled == 0) return vec3(1.0);
    int c = cascadeIndex(worldPos);
    if (c >= kCascades) return vec3(1.0);
    vec3 s = shadowInCascade(c, worldPos, n);
    // Blend into the next cascade near the end of this one, and fade out past the last.
    float d = dot(worldPos - uCameraPos, uCameraForward);
    float start = c == 0 ? 0.0 : uCascadeSplits[c - 1];
    float blend = smoothstep(0.85, 1.0, (d - start) / (uCascadeSplits[c] - start));
    if (blend > 0.0) {
        vec3 next = c + 1 < kCascades ? shadowInCascade(c + 1, worldPos, n) : vec3(1.0);
        s = mix(s, next, blend);
    }
    return s;
}

// Sunlight reaching worldPos: 0 = fully shadowed, 1 = lit, colored where it passed through glass,
// dimmed under clouds.
vec3 sunShadow(vec3 worldPos, vec3 n) { return sunShadowCascades(worldPos, n) * cloudShadow(worldPos); }

vec3 cascadeTint(vec3 worldPos) {
    if (uShowCascades == 0) return vec3(1.0);
    int c = cascadeIndex(worldPos);
    return c == 0 ? vec3(1.0, 0.6, 0.6) : c == 1 ? vec3(0.6, 1.0, 0.6) : c == 2 ? vec3(0.6, 0.6, 1.0)
         : c == 3 ? vec3(1.0, 1.0, 0.5) : vec3(1.0);
}

vec3 skyAmbient(vec3 n) {
    // Hemisphere light: sky from above, warm bounce from the ground below.
    float up = n.y * 0.5 + 0.5;
    return mix(uGroundColor, mix(uHorizonColor, uSkyColor, 0.5) * 0.6, up);
}

vec3 skyColor(vec3 dir) {
    float h = max(dir.y, 0.0);
    vec3 c = mix(uHorizonColor, uSkyColor, pow(h, 0.5));
    float sun = max(dot(dir, uSunDir), 0.0);
    c += uSunColor * (pow(sun, 800.0) * 20.0 + pow(sun, 8.0) * 0.15);
    return c;
}

vec3 applyFog(vec3 color, vec3 worldPos) {
    vec3 v = worldPos - uCameraPos;
    float d = length(v);
    // Fog density integrated along the view ray through exponential height fog.
    float b = max(uFogFalloff, 1e-6);
    float k = b * v.y;
    float shape = abs(k) > 1e-4 ? (1.0 - exp(-k)) / k : 1.0 - 0.5 * k;
    float amount = uFogDensity * exp(-b * max(uCameraPos.y, -200.0)) * d * shape;
    float f = 1.0 - exp(-amount);
    return mix(color, skyColor(v / max(d, 1e-4)), f);
}

vec3 toneMap(vec3 c) {
    // ACES fit by Krzysztof Narkowicz, then gamma.
    c *= uExposure;
    c = clamp((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14), 0.0, 1.0);
    return pow(c, vec3(1.0 / 2.2));
}

// --- Point lights ------------------------------------------------------------
#include "lights.glsl"
uniform samplerCubeArrayShadow uPointShadows;
uniform samplerCubeArray uPointShadowTint; // light color after passing through glass
uniform int uPointShadowsEnabled;
uniform int uClusteredLights; // 0 = test every light at every pixel (for comparison)

// Light reaching p from all point lights, shaded with Lambert + Blinn-Phong.
// diffuse = albedo * (1 - metallic); f0 = specular color at normal incidence.
vec3 pointLighting(vec3 p, vec3 n, vec3 v, vec3 diffuse, vec3 f0, float shininess) {
    vec3 sum = vec3(0.0);
    uint cluster = clusterIndex(p);
    int count = uClusteredLights != 0 ? int(uClusterCount[cluster]) : uLightCount;
    for (int k = 0; k < count; ++k) {
        int i = uClusteredLights != 0 ? int(uClusterLights[cluster * kMaxLightsPerCluster + uint(k)]) : k;
        vec3 lp = uLights[i].posRange.xyz;
        float range = uLights[i].posRange.w;
        vec3 L = lp - p;
        float d2 = dot(L, L);
        if (d2 > range * range) continue;
        float d = sqrt(d2);
        L /= d;
        float ndl = dot(n, L);
        if (ndl <= 0.0) continue;

        // Inverse square, windowed so it reaches exactly zero at the range.
        float w = clamp(1.0 - pow(d / range, 4.0), 0.0, 1.0);
        float atten = w * w / (d2 + 1.0);

        vec3 shadow = vec3(1.0);
        int slot = int(uLights[i].params.x);
        if (slot >= 0 && uPointShadowsEnabled != 0) {
            vec3 toFrag = (p + n * 0.06) - lp;
            float s = texture(uPointShadows, vec4(toFrag, float(slot)), length(toFrag) / range - 0.02 / range);
            if (s <= 0.0) continue;
            shadow = s * texture(uPointShadowTint, vec4(toFrag, float(slot))).rgb;
        }

        vec3 radiance = uLights[i].colorIntensity.rgb * uLights[i].colorIntensity.a * atten * shadow;
        vec3 h = normalize(v + L);
        vec3 F = f0 + (1.0 - f0) * pow(1.0 - max(dot(h, v), 0.0), 5.0);
        float spec = (shininess + 8.0) / 25.13 * pow(max(dot(n, h), 0.0), shininess);
        sum += radiance * ndl * (diffuse + F * spec);
    }
    return sum;
}

// --- Voxel water waves (VoxelRenderSettings::Waves) ------------------------------------------
uniform vec4 uWaves;   // amplitude (m), longest wavelength (m), speed scale, foam
uniform vec2 uWaveDir; // unit, direction of travel (x, z)
uniform float uWaveTime;

// Wave height at world (x, z), -1 (trough) .. 1 crest: four wave trains of falling length spread
// around the main direction, each at its deep-water speed (the renderer works out per frame each
// train's direction times wavenumber, uWaveK, and its phase, uWavePhase). Crests are sharpened.
uniform vec2 uWaveK[4];
uniform vec4 uWavePhase;
float waveHeight(vec2 p) {
    vec4 a = vec4(dot(uWaveK[0], p), dot(uWaveK[1], p), dot(uWaveK[2], p), dot(uWaveK[3], p)) - uWavePhase;
    float h = dot(vec4(1.0, 0.6, 0.38, 0.22) / 2.2, sin(a));
    return 1.0 - 2.0 * pow(0.5 - 0.5 * h, 1.4); // narrower crests, wider troughs
}