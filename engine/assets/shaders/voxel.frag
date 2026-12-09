#version 460 core
// Opaque pass: raymarches one voxel object and shades the first opaque hit. Glass is skipped
// here and drawn over the result by voxel_glass.frag.
in vec3 vLocalPos;

#include "voxel_common.glsl"
#include "lighting.glsl"

uniform mat4 uViewProj;
uniform mat4 uModel;
uniform mat4 uInvModel;
uniform float uVoxelSize;
uniform int uSelfShadows;
uniform int uAmbientOcclusion;
uniform int uShowNormals;
uniform int uSmoothNormals; // shade with the local surface direction instead of the cube face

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

void main() {
    vec3 ro = (uInvModel * vec4(uCameraPos, 1.0)).xyz;
    vec3 rd = safeDir(normalize(vLocalPos - ro));

    vec2 tb = intersectBox(ro, 1.0 / rd);
    if (tb.x > tb.y || tb.y < 0.0) discard;
    float tStart = max(tb.x, 0.0);

    int maxSteps = int(uDims.x + uDims.y + uDims.z) + 2;
    ivec3 cell; vec3 nLocal; float t;
    if (!march(ro, rd, tStart, tb.y, maxSteps, true, cell, nLocal, t)) discard;
    if (nLocal == vec3(0.0)) nLocal = entryNormal(ro, rd);

    vec3 hitLocal = ro + rd * t;
    vec3 hitWorld = (uModel * vec4(hitLocal, 1.0)).xyz;
    vec4 clip = uViewProj * vec4(hitWorld, 1.0);
    gl_FragDepth = clip.z / clip.w; // reversed Z: 1 at the near plane, 0 far away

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
    bool glass = mat.a > 0.5;
    albedo *= 0.92 + 0.16 * hash(cell); // per-voxel variation, gives the "voxel" look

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

    // Simple physically-inspired shading: Lambert diffuse + normalized Blinn-Phong specular,
    // Schlick fresnel, and a sky reflection for smooth surfaces.
    vec3 v = normalize(uCameraPos - hitWorld);
    vec3 h = normalize(v + uSunDir);
    vec3 f0 = mix(vec3(glass ? 0.08 : 0.04), albedo, metallic);
    float fres = pow(1.0 - max(dot(n, v), 0.0), 5.0);
    vec3 F = f0 + (1.0 - f0) * fres;
    float shininess = min(2.0 / (roughness * roughness * roughness * roughness) - 2.0, 2048.0);
    float spec = (shininess + 8.0) / 25.13 * pow(max(dot(n, h), 0.0), shininess);
    vec3 diffuse = albedo * (1.0 - metallic) * (glass ? 0.35 : 1.0);

    vec3 direct = diffuse * uSunColor * ndl * shadow;
    direct += F * spec * uSunColor * ndl * shadow;
    vec3 ambient = diffuse * skyAmbient(n) * ao;
    // Ambient specular: sharp sky reflection for smooth surfaces, blurry sky light for rough ones.
    float smoothness = (1.0 - roughness) * (1.0 - roughness);
    vec3 refl = mix(skyAmbient(n), skyColor(reflect(-v, n)) * 0.6, smoothness);
    ambient += F * refl * ao * mix(metallic, 1.0, smoothness);
    direct += pointLighting(hitWorld, n, v, diffuse, f0, shininess);
    direct += albedo * emissive;

    vec3 tint = cascadeTint(hitWorld);
    outDirect = vec4(direct * tint, 1.0);
    outAmbient = vec4(ambient * tint, 1.0);
}
