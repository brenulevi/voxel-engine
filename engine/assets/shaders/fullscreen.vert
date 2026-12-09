#version 460 core
// One triangle that covers the screen. No vertex buffer needed.
out vec2 vNdc;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * 2.0 - 1.0;
    vNdc = p;
    gl_Position = vec4(p, 0.0, 1.0); // at the far plane with reversed Z (sky); post passes ignore depth
}
