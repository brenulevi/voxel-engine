#version 460 core
layout(location = 0) in vec3 aPos; // unit cube

uniform mat4 uViewProj;
uniform mat4 uModel;   // grid units -> world
uniform vec3 uDims;

out vec3 vLocalPos;    // position on the box surface, in grid units

void main() {
    vLocalPos = aPos * uDims;
    gl_Position = uViewProj * uModel * vec4(vLocalPos, 1.0);
}
