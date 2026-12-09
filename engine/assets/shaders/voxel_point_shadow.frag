#version 460 core
// Point light shadow pass (one cube face): rays from the light through each pixel.
//   uTintPass = 0: distance / range of the first opaque voxel as depth (glass is skipped).
//   uTintPass = 1: color of the light that got through glass, depth-tested against pass 0.
in vec3 vLocalPos;

#include "voxel_common.glsl"

uniform mat4 uModel;
uniform mat4 uInvModel;
uniform vec3 uLightPos;    // world
uniform float uRange;      // world
uniform float uMinDist;    // world; occluders closer than this are ignored (the lamp's own voxels)
uniform int uTintPass;

layout(location = 0) out vec4 outTint;

void main() {
    vec3 ro = (uInvModel * vec4(uLightPos, 1.0)).xyz;
    vec3 rd = safeDir(normalize(vLocalPos - ro));
    float localPerWorld = length(mat3(uInvModel) * vec3(1.0, 0.0, 0.0));

    vec2 tb = intersectBox(ro, 1.0 / rd);
    float tStart = max(max(tb.x, 0.0), uMinDist * localPerWorld);
    if (tStart > tb.y) discard;

    int maxSteps = int(uDims.x + uDims.y + uDims.z) + 2;
    vec3 T = vec3(1.0);
    float t, glassT;
    bool blocked = marchShadow(ro, rd, tStart, tb.y, maxSteps, T, t, glassT);
    if (uTintPass == 0) {
        if (!blocked) discard;
    } else {
        if (glassT < 0.0) discard;
        t = glassT;
    }
    vec3 hitWorld = (uModel * vec4(ro + rd * t, 1.0)).xyz;
    gl_FragDepth = clamp(length(hitWorld - uLightPos) / uRange, 0.0, 1.0);
    outTint = vec4(T, 1.0);
}
