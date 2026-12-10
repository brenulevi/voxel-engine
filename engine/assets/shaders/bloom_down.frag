#version 460 core
// Bloom downsample (dual filter): the center and four diagonal half-texel taps of the source.
in vec2 vNdc;
uniform sampler2D uSource;
uniform vec2 uTexel; // 1 / source size
out vec4 fragColor;
void main() {
    vec2 uv = vNdc * 0.5 + 0.5;
    vec3 c = texture(uSource, uv).rgb * 4.0;
    c += texture(uSource, uv + uTexel * vec2(-1.0, -1.0)).rgb;
    c += texture(uSource, uv + uTexel * vec2(1.0, -1.0)).rgb;
    c += texture(uSource, uv + uTexel * vec2(-1.0, 1.0)).rgb;
    c += texture(uSource, uv + uTexel * vec2(1.0, 1.0)).rgb;
    fragColor = vec4(c / 8.0, 1.0);
}
