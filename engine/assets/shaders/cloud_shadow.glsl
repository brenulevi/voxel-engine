// Shadows of the cloud layers on whatever the sun lights (included by lighting.glsl).
// CloudRenderer::prepare() fills the block and binds the layers' baked light volumes each frame;
// their bottom row holds the cloud density between the layer's base and the sun.
const int kCloudShadowLayers = 3;
struct CloudShadowLayer {
    vec4 originVoxel; // xyz grid origin (m), w voxel size (m)
    vec4 params;      // x extinction per meter, y grid height (voxels), z 1 = on
};
layout(std140, binding = 5) uniform CloudShadowBlock {
    CloudShadowLayer uCloudShadowLayers[kCloudShadowLayers];
    vec4 uCloudShadowInfo; // x strength (0 = no cloud shadows)
};
layout(binding = 24) uniform sampler3D uCloudShadowTex[kCloudShadowLayers];

float cloudShadow(vec3 p) {
    if (uCloudShadowInfo.x <= 0.0) return 1.0;
    vec3 sun = normalize(uSunDir);
    if (sun.y < 0.02) return 1.0;
    float tau = 0.0;
    for (int l = 0; l < kCloudShadowLayers; ++l) {
        CloudShadowLayer c = uCloudShadowLayers[l];
        if (c.params.z == 0.0 || p.y > c.originVoxel.y) continue; // only layers above p
        vec3 q = p + sun * ((c.originVoxel.y - p.y) / sun.y);   // where the sun ray meets the layer's base
        vec2 g = (q.xz - c.originVoxel.xz) / c.originVoxel.w;
        vec3 uvw = vec3(g.x / 256.0, 0.5 / c.params.y, g.y / 256.0);
        tau += texture(uCloudShadowTex[l], uvw).r * c.params.x * c.originVoxel.w;
    }
    return mix(1.0, exp(-tau), uCloudShadowInfo.x);
}
