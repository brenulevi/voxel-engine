#version 460 core
// Adds the light sprites and their bloom over the tone-mapped frame (additive blending).
// Tone mapping keeps the hue (a red light stays red), and only very bright cores wash out to white.
in vec2 vNdc;
uniform sampler2D uGlow;
uniform sampler2D uBloom;
uniform float uBloomStrength;
uniform float uExposure;
out vec4 fragColor;
void main() {
    vec2 uv = vNdc * 0.5 + 0.5;
    vec3 c = (texture(uGlow, uv).rgb + texture(uBloom, uv).rgb * uBloomStrength) * uExposure;
    float L = max(c.r, max(c.g, c.b));
    if (L < 1e-4) discard;
    vec3 hue = c / L;
    float t = 1.0 - exp(-L);
    vec3 m = t * mix(hue, vec3(1.0), smoothstep(3.0, 40.0, L) * 0.7);
    // Added after gamma, so faint glow would end in a visible step where it is cut off: fade the
    // faintest values out instead.
    fragColor = vec4(pow(m, vec3(1.0 / 2.2)) * smoothstep(0.001, 0.03, L), 1.0);
}
