// Upsamples the low-resolution clouds (CloudRenderer::march) for the composite. Of the 4 nearest
// low-res texels, the ones whose scene distance matches this pixel's win, so clouds don't bleed
// over terrain edges.
uniform int uCloudsOn;
uniform sampler2D uCloudBack;  // behind the nearest glass: rgb light (premultiplied, HDR), a transmittance
uniform sampler2D uCloudFront; // in front of it
uniform sampler2D uCloudDist;  // scene distance the low-res pixel used
uniform vec2 uCloudLowSize;

// dist: this pixel's camera-relative scene distance (1e6 for sky).
void cloudsAt(vec2 uv, float dist, out vec4 back, out vec4 front) {
    back = front = vec4(0.0, 0.0, 0.0, 1.0);
    if (uCloudsOn == 0) return;
    vec2 lp = uv * uCloudLowSize - 0.5;
    ivec2 i0 = ivec2(floor(lp));
    vec2 f = fract(lp);
    ivec2 maxI = ivec2(uCloudLowSize) - 1;
    vec4 sumB = vec4(0.0), sumF = vec4(0.0);
    float wsum = 0.0;
    float bestDiff = 1e30;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
            ivec2 p = clamp(i0 + ivec2(x, y), ivec2(0), maxI);
            vec4 b = texelFetch(uCloudBack, p, 0);
            vec4 fr = texelFetch(uCloudFront, p, 0);
            float d = texelFetch(uCloudDist, p, 0).r;
            float diff = abs(d - dist) / max(min(d, dist), 1.0);
            float wb = (x == 1 ? f.x : 1.0 - f.x) * (y == 1 ? f.y : 1.0 - f.y);
            float w = wb / (0.02 + diff);
            sumB += b * w;
            sumF += fr * w;
            wsum += w;
            if (diff < bestDiff) { bestDiff = diff; back = b; front = fr; }
        }
    if (wsum > 1e-4) {
        back = sumB / wsum;
        front = sumF / wsum;
    }
}
