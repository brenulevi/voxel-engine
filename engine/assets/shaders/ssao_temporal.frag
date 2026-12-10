#version 460 core
// Temporal accumulation for SSAO, at AO resolution. Reprojects each pixel into the previous
// frame and blends a fraction of the new (noisy) AO into the history there. History is
// dropped where the previous depth or normal doesn't match (disocclusion, moving objects).
// Output: r = AO, g = view depth (clip w), ba = octahedral world normal.
in vec2 vNdc;

uniform sampler2D uAO;       // this frame's raw AO
uniform sampler2D uHistory;  // previous output (RGBA16F)
uniform sampler2D uDepth;    // full-res depth
uniform sampler2D uNormal;   // full-res normal
uniform mat4 uInvViewProj;
uniform mat4 uViewProj;
uniform mat4 uPrevViewProj;
uniform int uScale;
uniform int uHistoryValid;
uniform float uBlend;        // weight of the new frame

out vec4 outHist;

vec2 octEncode(vec3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 e = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e;
}
vec3 octDecode(vec2 e) {
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

void main() {
    ivec2 ap = ivec2(gl_FragCoord.xy);
    ivec2 pix = ap * uScale;
    vec4 nTex = texelFetch(uNormal, pix, 0);
    float raw = texelFetch(uAO, ap, 0).r;
    if (nTex.a == 0.0) { outHist = vec4(1.0, 0.0, 0.0, 0.0); return; } // sky

    vec2 fullSize = vec2(textureSize(uDepth, 0));
    vec2 uv = (vec2(pix) + 0.5) / fullSize;
    float d = texelFetch(uDepth, pix, 0).r;
    vec4 w = uInvViewProj * vec4(uv * 2.0 - 1.0, d, 1.0);
    vec3 world = w.xyz / w.w;
    vec3 n = normalize(nTex.xyz * 2.0 - 1.0);
    float clipW = (uViewProj * vec4(world, 1.0)).w;

    float ao = raw;
    if (uHistoryValid != 0) {
        vec4 pc = uPrevViewProj * vec4(world, 1.0);
        if (pc.w > 0.0) {
            vec2 puv = pc.xy / pc.w * 0.5 + 0.5;
            if (all(greaterThanEqual(puv, vec2(0.0))) && all(lessThan(puv, vec2(1.0)))) {
                vec4 h = texelFetch(uHistory, ivec2(puv * vec2(textureSize(uHistory, 0))), 0);
                bool depthOk = abs(h.g - pc.w) < 0.02 * pc.w + 0.02;
                bool normalOk = h.g > 0.0 && dot(octDecode(h.ba), n) > 0.9;
                if (depthOk && normalOk) ao = mix(h.r, raw, uBlend);
            }
        }
    }
    outHist = vec4(ao, clipW, octEncode(n));
}
