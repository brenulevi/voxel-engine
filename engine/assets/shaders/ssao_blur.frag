#version 460 core
// 4x4 blur matching the SSAO noise pattern, skipping samples across depth edges.
// Works at AO resolution; depth comes from the full-res texel each AO pixel was computed at.
in vec2 vNdc;

uniform sampler2D uAO;       // raw AO (R8) or temporal history (.r)
uniform sampler2D uDepth;
uniform mat4 uInvProj;
uniform int uScale;

out float outAO;

float viewZ(ivec2 ap) {
    ivec2 pix = ap * uScale;
    vec2 uv = (vec2(pix) + 0.5) / vec2(textureSize(uDepth, 0));
    vec4 v = uInvProj * vec4(uv * 2.0 - 1.0, texelFetch(uDepth, pix, 0).r, 1.0);
    return v.z / v.w;
}

void main() {
    ivec2 ap = ivec2(gl_FragCoord.xy);
    ivec2 maxAp = textureSize(uAO, 0) - 1;
    float z0 = viewZ(ap);
    float sum = 0.0, wsum = 0.0;
    for (int y = -2; y < 2; ++y)
        for (int x = -2; x < 2; ++x) {
            ivec2 q = clamp(ap + ivec2(x, y), ivec2(0), maxAp);
            float w = 1.0 / (1.0 + abs(viewZ(q) - z0) * 20.0);
            sum += texelFetch(uAO, q, 0).r * w;
            wsum += w;
        }
    outAO = sum / wsum;
}
