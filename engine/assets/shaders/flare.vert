#version 460 core
// Lens flare elements as instanced screen quads (LensFlareRenderer).
struct Element {
    vec4 centerHalf; // xy NDC center, zw NDC half size
    vec4 color;      // rgb, a intensity
    vec4 params;     // x shape, y sides, z softness, w rotation
};
layout(std430, binding = 3) readonly buffer Elements { Element uElements[]; };
uniform sampler2D uVisibility; // 1x1, smoothed sun visibility

out vec2 vLocal;
flat out vec4 vColor;
flat out vec4 vParams;
flat out vec2 vHalf;

void main() {
    const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
    Element e = uElements[gl_InstanceID];
    float vis = texelFetch(uVisibility, ivec2(0), 0).r;
    vec2 q = corners[gl_VertexID];
    vLocal = q;
    vColor = vec4(e.color.rgb, e.color.a * vis);
    vParams = e.params;
    vHalf = e.centerHalf.zw;
    gl_Position = vColor.a > 1e-4 ? vec4(e.centerHalf.xy + q * e.centerHalf.zw, 0.0, 1.0) : vec4(2.0, 2.0, 2.0, 1.0);
}
