// Point light buffer and clustered light lists, shared by lighting.glsl and light_cluster.comp.
//
// Clustered lighting: the view frustum is cut into a 16 x 9 x 24 grid of cells ("clusters"),
// with depth slices that get thicker with distance. light_cluster.comp lists the lights that
// reach each cluster once per frame, so a pixel only loops over the lights of its own cluster.
struct GpuLight {
    vec4 posRange;       // xyz position, w range
    vec4 colorIntensity; // rgb color, a intensity (brightness at 1 m)
    vec4 params;         // x shadow slot (-1 = none), y min occluder distance
    vec4 pad;
};

#ifdef LIGHT_CLUSTER_WRITE
#define CLUSTER_ACCESS writeonly
#else
#define CLUSTER_ACCESS readonly
#endif

const uvec3 kClusterGrid = uvec3(16u, 9u, 24u);
const uint kMaxLightsPerCluster = 128u;

layout(std430, binding = 0) readonly buffer LightBuffer { GpuLight uLights[]; };
layout(std430, binding = 1) CLUSTER_ACCESS buffer ClusterCounts { uint uClusterCount[]; };
layout(std430, binding = 2) CLUSTER_ACCESS buffer ClusterLights { uint uClusterLights[]; };

uniform int uLightCount;
uniform mat4 uClusterView;  // camera view matrix
uniform vec2 uClusterTan;   // tan(fovY / 2) * aspect, tan(fovY / 2)
uniform vec2 uClusterDepth; // near and far view depth of the cluster grid

uint clusterSlice(float depth) {
    float near = uClusterDepth.x, far = uClusterDepth.y;
    float s = log(max(depth, near) / near) / log(far / near) * float(kClusterGrid.z);
    return uint(clamp(s, 0.0, float(kClusterGrid.z - 1u)));
}

// Cluster that contains world position p.
uint clusterIndex(vec3 p) {
    vec3 v = (uClusterView * vec4(p, 1.0)).xyz;
    float depth = max(-v.z, uClusterDepth.x);
    vec2 ndc = v.xy / (depth * uClusterTan);
    uvec2 tile = uvec2(clamp((ndc * 0.5 + 0.5) * vec2(kClusterGrid.xy), vec2(0.0), vec2(kClusterGrid.xy) - 1.0));
    return tile.x + tile.y * kClusterGrid.x + clusterSlice(depth) * kClusterGrid.x * kClusterGrid.y;
}
