// Shared by the cloud shaders. Must match CloudRenderer::kGridXZ.
const int kCloudXZ = 256;
const int kCloudBrick = 8; // empty-space skipping bricks are 8x8x8 voxels

// Integer hash (pcg3d-style), good enough for value noise.
uint cloudHash(uvec3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v.x ^ v.y ^ v.z;
}

ivec3 wrapCell(ivec3 c) { return ivec3(c.x & (kCloudXZ - 1), c.y, c.z & (kCloudXZ - 1)); }
