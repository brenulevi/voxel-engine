#version 460 core
// Sun shadow pass, run twice per cascade with parallel rays along the light direction:
//   uTintPass = 0: depth of the first opaque voxel (glass is skipped, so light gets through it).
//   uTintPass = 1: color of the light that got through glass in front of that opaque depth.
//                  Depth-tested against pass 0 and multiplied into the tint target.
in vec3 vLocalPos;

#include "voxel_common.glsl"

uniform mat4 uViewProj;   // light view-projection
uniform mat4 uModel;
uniform vec3 uLightDirLocal; // direction the light travels, in grid space, normalized
uniform int uTintPass;
uniform float uCasterOffset = 0.0; // voxels to push the written depth away from the light

layout(location = 0) out vec4 outTint;
#ifdef VOXEL_FRONT_FACES
// voxel_shadow_front.frag: front faces (as seen from the sun) are rasterized and the ray starts on
// them, so the hit is never nearer the light than the face. With normal Z and GL_LESS the depth
// written is >= the rasterized depth; declaring that keeps early depth testing on.
layout(depth_greater) out float gl_FragDepth;
#endif

void main() {
    vec3 rd = safeDir(uLightDirLocal);
    vec3 ro = vLocalPos; // front face of the box as seen from the light
    vec2 tb = intersectBox(ro, 1.0 / rd);
    if (tb.y < 0.0) discard;

    int maxSteps = int(uDims.x + uDims.y + uDims.z) + 2;
    vec3 T = vec3(1.0);
    float t, glassT;
    bool blocked = marchShadow(ro, rd, max(tb.x, 0.0), tb.y, maxSteps, T, t, glassT);
    if (uTintPass == 0) {
        if (!blocked) discard;
    } else {
        if (glassT < 0.0) discard;
        t = glassT;
    }
    // Coarse casters standing in for finer geometry (far terrain under the near tiles, in the
    // outer cascades) are pushed away from the sun so they don't shadow the fine surface they
    // approximate. Only ever increases depth, so depth_greater holds.
    t += uCasterOffset;
    vec4 clip = uViewProj * uModel * vec4(ro + rd * t, 1.0);
    gl_FragDepth = (clip.z / clip.w) * 0.5 + 0.5;
    outTint = vec4(T, 1.0);
}
