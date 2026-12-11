#version 460 core
// One camera-facing quad per light (instanced), sized in pixels. The bulb's real angular size is
// kept up close; far away it never shrinks below uMinRadius pixels, and its brightness is set so
// the light reaching the eye is right for the distance (intensity / d^2, through the fog), spread
// over the quad as a gaussian. So a lamp 5 km away is a dim, single-pixel point, not nothing.
struct Sprite {
    vec4 posSize;        // xyz position, w bulb diameter (m)
    vec4 colorIntensity; // rgb, a intensity (brightness at 1 m)
    vec4 dirCone;        // xyz direction it shines in (0 = all), w cos(half angle) (< -1.5 = none)
};
layout(std430, binding = 3) readonly buffer SpriteBuffer { Sprite uSprites[]; };

uniform mat4 uViewProj;
uniform mat4 uInvViewProj;
uniform vec3 uCameraPos;
uniform vec2 uScreenSize;
uniform float uPixelAngle;  // radians per pixel
uniform float uMinRadius;   // pixels (gaussian sigma floor)
uniform float uMaxRadiance;
uniform float uFogDensity;  // per meter at y = 0 (already scaled for lights)
uniform float uFogFalloff;
uniform sampler2D uSceneDepth; // reversed Z, 0..1
uniform sampler2D uCloudT;     // total cloud transmittance up to the scene (r), low resolution
uniform int uHasClouds;

out vec2 vOffset;          // pixels from the sprite center
flat out vec3 vRadiance;   // at the center
flat out float vInvTwoSigma2;

float fogTransmittance(vec3 p) {
    // Same height fog integral as applyFog in lighting.glsl.
    vec3 v = p - uCameraPos;
    float d = length(v);
    float b = max(uFogFalloff, 1e-6);
    float k = b * v.y;
    float shape = abs(k) > 1e-4 ? (1.0 - exp(-k)) / k : 1.0 - 0.5 * k;
    return exp(-uFogDensity * exp(-b * max(uCameraPos.y, -200.0)) * d * shape);
}

void cull() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); vRadiance = vec3(0.0); vInvTwoSigma2 = 1.0; vOffset = vec2(0.0); }

void main() {
    Sprite s = uSprites[gl_InstanceID];
    vec3 p = s.posSize.xyz;
    vec3 toCam = uCameraPos - p;
    float d = max(length(toCam), 1e-3);
    vec4 clip = uViewProj * vec4(p, 1.0);
    if (clip.w <= 0.05) { cull(); return; }

    float cone = 1.0;
    if (s.dirCone.w > -1.5) {
        float c = dot(toCam / d, s.dirCone.xyz);
        cone = smoothstep(s.dirCone.w - 0.08, s.dirCone.w + 0.04, c);
        if (cone <= 0.0) { cull(); return; }
    }

    // Size: real angular radius, at least uMinRadius pixels of gaussian.
    float rPhys = s.posSize.w * 0.5 / d / uPixelAngle;
    float sigma = max(rPhys * 0.6, uMinRadius);
    vec2 ndc = clip.xy / clip.w;

    // Hidden behind the scene? Compare the depth under the center with the light's distance.
    vec2 uv = ndc * 0.5 + 0.5;
    if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0)))) {
        float z = texture(uSceneDepth, uv).r;
        if (z > 0.0) { // 0 = sky
            vec4 w = uInvViewProj * vec4(ndc, z, 1.0);
            float sceneDist = length(w.xyz / w.w - uCameraPos);
            if (sceneDist < d - (s.posSize.w + 0.25 + d * 0.004)) { cull(); return; }
        }
    }

    // Clouds in front (far pass only).
    float clouds = 1.0;
    if (uHasClouds != 0) clouds = textureLod(uCloudT, clamp(uv, vec2(0.0), vec2(1.0)), 0.0).r;

    // Light reaching the eye, spread over the gaussian (sum of exp(-r^2 / 2 sigma^2) = 2 pi sigma^2).
    float irradiance = s.colorIntensity.a * cone * fogTransmittance(p) * clouds / (d * d);
    float peak = irradiance / (uPixelAngle * uPixelAngle) / (6.2831853 * sigma * sigma);
    vec3 radiance = s.colorIntensity.rgb * peak;
    float m = max(radiance.r, max(radiance.g, radiance.b));
    if (m > uMaxRadiance) radiance *= uMaxRadiance / m;
    if (m < 1e-4) { cull(); return; }
    // The quad reaches out to where the gaussian falls below a level the eye can't see, so bright
    // lights don't show a square edge.
    m = max(radiance.r, max(radiance.g, radiance.b));
    float halfSize = min(sigma * sqrt(2.0 * log(max(m / 0.002, 2.0))) + 1.0, 512.0);
    vec2 marginNdc = 2.0 * halfSize / uScreenSize;
    if (any(greaterThan(abs(ndc), 1.0 + marginNdc))) { cull(); return; }

    const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
    vec2 c = corners[gl_VertexID] * halfSize;
    vOffset = c;
    vRadiance = radiance;
    vInvTwoSigma2 = 1.0 / (2.0 * sigma * sigma);
    gl_Position = vec4(clip.xy + c * (2.0 / uScreenSize) * clip.w, 0.0, clip.w);
}
