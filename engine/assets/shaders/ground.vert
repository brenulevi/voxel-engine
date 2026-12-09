#version 460 core
// Big quad on the y = 0 plane, centered under the camera. No vertex buffer needed.
uniform mat4 uViewProj;
uniform vec3 uCameraPos;

out vec3 vWorldPos;

const vec2 kCorners[6] = vec2[](vec2(-1,-1), vec2(1,-1), vec2(1,1), vec2(-1,-1), vec2(1,1), vec2(-1,1));
const float kExtent = 500.0;

void main() {
    vec2 c = kCorners[gl_VertexID] * kExtent + uCameraPos.xz;
    vWorldPos = vec3(c.x, 0.0, c.y);
    gl_Position = uViewProj * vec4(vWorldPos, 1.0);
}
