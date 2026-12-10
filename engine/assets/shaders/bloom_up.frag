#version 460 core
// Bloom upsample: a 3x3 tent over the smaller level, added (blending) into the bigger one.
in vec2 vNdc;
uniform sampler2D uSource;
uniform vec2 uTexel;   // 1 / source size
uniform float uRadius; // in source texels
uniform float uWeight; // how much of the wider level is added
out vec4 fragColor;
void main() {
    vec2 uv = vNdc * 0.5 + 0.5;
    vec2 o = uTexel * uRadius;
    vec3 c = texture(uSource, uv).rgb * 4.0;
    c += (texture(uSource, uv + vec2(o.x, 0)).rgb + texture(uSource, uv - vec2(o.x, 0)).rgb +
          texture(uSource, uv + vec2(0, o.y)).rgb + texture(uSource, uv - vec2(0, o.y)).rgb) * 2.0;
    c += texture(uSource, uv + o).rgb + texture(uSource, uv - o).rgb +
         texture(uSource, uv + vec2(o.x, -o.y)).rgb + texture(uSource, uv + vec2(-o.x, o.y)).rgb;
    fragColor = vec4(c / 16.0 * uWeight, 1.0);
}
