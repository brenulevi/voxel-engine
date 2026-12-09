#version 460 core
// Screen-space ambient occlusion (normal-oriented hemisphere). Gives contact darkening
// between separate objects and the ground, which per-voxel AO can't see.
in vec2 vNdc;

uniform sampler2D uDepth;
uniform sampler2D uNormal;
uniform mat4 uProj;
uniform mat4 uInvProj;
uniform mat3 uView;          // world -> view rotation, for normals
uniform vec3 uKernel[16];    // hemisphere samples (z up), denser near the center
uniform float uRadius;       // meters
uniform float uStrength;

out float outAO;

vec3 viewPos(vec2 uv) {
    float d = texture(uDepth, uv).r;
    vec4 v = uInvProj * vec4(uv * 2.0 - 1.0, d, 1.0); // reversed Z, 0..1
    return v.xyz / v.w;
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

void main() {
    vec2 uv = vNdc * 0.5 + 0.5;
    vec4 nTex = texture(uNormal, uv);
    if (nTex.a == 0.0) { outAO = 1.0; return; } // sky

    vec3 P = viewPos(uv);
    vec3 N = normalize(uView * (nTex.xyz * 2.0 - 1.0));

    // Random rotation around the normal per pixel (4x4 pattern, removed by the blur).
    float a = hash12(floor(mod(gl_FragCoord.xy, 4.0)) + 0.5) * 6.2831853;
    vec3 rnd = vec3(cos(a), sin(a), 0.0);
    vec3 T = normalize(rnd - N * dot(rnd, N));
    vec3 B = cross(N, T);
    mat3 TBN = mat3(T, B, N);

    // Scale the radius up a little with distance so far-away contact shadows don't vanish.
    float radius = uRadius * (1.0 + max(-P.z, 0.0) * 0.01);
    float occlusion = 0.0;
    for (int i = 0; i < 16; ++i) {
        vec3 S = P + TBN * uKernel[i] * radius;
        vec4 o = uProj * vec4(S, 1.0);
        vec2 suv = o.xy / o.w * 0.5 + 0.5;
        if (any(lessThan(suv, vec2(0.0))) || any(greaterThan(suv, vec2(1.0)))) continue;
        float sceneZ = viewPos(suv).z;
        float range = smoothstep(0.0, 1.0, radius / abs(P.z - sceneZ));
        // Bias grows with distance: depth precision drops far away and grazing surfaces
        // (the ground near the horizon) would otherwise occlude themselves in bands.
        float bias = 0.02 * radius + 0.004 * -P.z;
        occlusion += (sceneZ >= S.z + bias ? 1.0 : 0.0) * range;
    }
    float ao = pow(clamp(1.0 - occlusion / 16.0, 0.0, 1.0), uStrength);
    outAO = mix(ao, 1.0, smoothstep(40.0, 90.0, -P.z)); // fade out in the distance
}
