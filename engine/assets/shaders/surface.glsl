// Shading for opaque voxels, plus the near/far terrain blend.
// Include after lighting.glsl.

// Lambert diffuse + normalized Blinn-Phong specular, Schlick fresnel, sky reflection for smooth
// surfaces, and point lights. `shadow` is the sun visibility, `ao` scales ambient light.
void shadeSurface(vec3 albedo, float roughness, float metallic, bool glass, vec3 n, vec3 pos, vec3 shadow,
                  float ao, out vec3 direct, out vec3 ambient) {
    float ndl = max(dot(n, uSunDir), 0.0);
    vec3 v = normalize(uCameraPos - pos);
    vec3 h = normalize(v + uSunDir);
    vec3 f0 = mix(vec3(glass ? 0.08 : 0.04), albedo, metallic);
    float fres = pow(1.0 - max(dot(n, v), 0.0), 5.0);
    // Roughness-aware Schlick: rough surfaces don't turn into mirrors at grazing angles. Without
    // this, matte ground got a white sheen at a distance and on the edges of 10 cm steps.
    vec3 F = f0 + (max(vec3(1.0 - roughness), f0) - f0) * fres;
    // At least 1: roughness 1 gave 0, and pow(0, 0) is NaN on some GPUs (black pixels on NVIDIA).
    float shininess = clamp(2.0 / (roughness * roughness * roughness * roughness) - 2.0, 1.0, 2048.0);
    float spec = (shininess + 8.0) / 25.13 * pow(max(dot(n, h), 0.0), shininess);
    vec3 diffuse = albedo * (1.0 - metallic) * (glass ? 0.35 : 1.0);

    direct = diffuse * uSunColor * ndl * shadow;
    direct += F * spec * uSunColor * ndl * shadow;
    ambient = diffuse * skyAmbient(n) * ao;
    // Ambient specular: sharp sky reflection for smooth surfaces, blurry sky light for rough ones.
    float smoothness = (1.0 - roughness) * (1.0 - roughness);
    vec3 refl = mix(skyAmbient(n), skyColor(reflect(-v, n)) * 0.6, smoothness);
    ambient += F * refl * ao * mix(metallic, 1.0, smoothness);
    direct += pointLighting(pos, n, v, diffuse, f0, shininess);
}

// 0..1 hash of a voxel cell, for the per-voxel brightness variation.
float cellHash(ivec3 c) {
    uint h = uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^ uint(c.z) * 83492791u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float(h & 0xFFFFu) / 65535.0;
}

// --- Near terrain <-> far (LOD) terrain blend ----------------------------------------------
// Over a band at the edge of the near area both are drawn: near voxels drop out pixel by pixel
// (dithered) as distance grows and the bigger far voxels under them show through. Far tiles hide
// where near tiles are fully shown.
uniform vec2 uFadeFocus;    // world x, z the terrain streams around
uniform float uFadeAlt;     // focus height above the ground (counts as distance)
uniform vec2 uFadeRange;    // near voxels fully shown before x, gone after y (m)
uniform sampler2D uTileMask; // 1 where a near tile is loaded; texel = one tile
uniform ivec2 uMaskOrigin;   // tile coordinate of texel (0, 0)
uniform int uMaskSize;
uniform float uTileSize;     // near tile size (m)

float terrainDistance(vec3 p) {
    vec2 d = p.xz - uFadeFocus;
    return sqrt(dot(d, d) + uFadeAlt * uFadeAlt);
}
// 0 = all near, 1 = all far.
float terrainFade(vec3 p) { return smoothstep(uFadeRange.x, uFadeRange.y, terrainDistance(p)); }
// Interleaved gradient noise: a dither pattern without visible repeats.
float ditherNoise() { return fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))); }
// For far tiles: true where a near tile is loaded and fully shown.
bool hiddenUnderNearTerrain(vec3 p) {
    if (terrainDistance(p) >= uFadeRange.x) return false;
    ivec2 t = ivec2(floor(p.xz / uTileSize)) - uMaskOrigin;
    return all(greaterThanEqual(t, ivec2(0))) && all(lessThan(t, ivec2(uMaskSize))) && texelFetch(uTileMask, t, 0).r > 0.5;
}
