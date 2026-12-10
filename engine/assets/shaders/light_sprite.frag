#version 460 core
in vec2 vOffset;
flat in vec3 vRadiance;
flat in float vInvTwoSigma2;
out vec4 fragColor;
void main() {
    float g = exp(-dot(vOffset, vOffset) * vInvTwoSigma2);
    vec3 c = vRadiance * g;
    if (max(c.r, max(c.g, c.b)) < 0.0005) discard;
    fragColor = vec4(c, 1.0);
}
