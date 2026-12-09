#version 460 core
// 4x4 blur matching the SSAO noise pattern, skipping samples across depth edges.
in vec2 vNdc;

uniform sampler2D uAO;
uniform sampler2D uDepth;
uniform mat4 uInvProj;

out float outAO;

float viewZ(vec2 uv) {
    vec4 v = uInvProj * vec4(uv * 2.0 - 1.0, texture(uDepth, uv).r * 2.0 - 1.0, 1.0);
    return v.z / v.w;
}

void main() {
    vec2 texel = 1.0 / vec2(textureSize(uAO, 0));
    vec2 uv = vNdc * 0.5 + 0.5;
    float z0 = viewZ(uv);
    float sum = 0.0, wsum = 0.0;
    for (int y = -2; y < 2; ++y)
        for (int x = -2; x < 2; ++x) {
            vec2 o = (vec2(x, y) + 0.5) * texel;
            float w = 1.0 / (1.0 + abs(viewZ(uv + o) - z0) * 20.0);
            sum += texture(uAO, uv + o).r * w;
            wsum += w;
        }
    outAO = sum / wsum;
}
