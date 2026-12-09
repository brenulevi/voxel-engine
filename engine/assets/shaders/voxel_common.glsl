// Shared voxel raymarching code. Included by voxel.frag and voxel_shadow.frag.
uniform usampler3D uVoxels;  // palette index per voxel, 0 = empty
uniform vec3 uDims;
uniform sampler2D uPalette;   // 256x1, sRGB -> linear on fetch
uniform sampler2D uMaterials; // 256x1: roughness, metallic, emissive / 10, glass

bool insideGrid(ivec3 c) {
    return all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, ivec3(uDims)));
}

uint voxelAt(ivec3 c) {
    return texelFetch(uVoxels, c, 0).r;
}

bool isGlass(uint v) {
    return texelFetch(uMaterials, ivec2(int(v), 0), 0).a > 0.5;
}

// Solid for ambient occlusion: glass doesn't darken its neighbours.
bool solidAt(ivec3 c) {
    if (!insideGrid(c)) return false;
    uint v = voxelAt(c);
    return v != 0u && !isGlass(v);
}

vec3 safeDir(vec3 d) {
    return mix(d, vec3(1e-6), equal(d, vec3(0.0))); // avoid division by zero
}

vec2 intersectBox(vec3 ro, vec3 invD) {
    vec3 t0 = (vec3(0.0) - ro) * invD;
    vec3 t1 = (uDims - ro) * invD;
    vec3 tmin = min(t0, t1), tmax = max(t0, t1);
    return vec2(max(max(tmin.x, tmin.y), tmin.z), min(min(tmax.x, tmax.y), tmax.z));
}

// DDA (Amanatides & Woo). Returns true on hit; cell/normal/t describe the first solid voxel.
// With skipGlass, glass voxels are passed through (the opaque pass; glass is drawn afterwards).
bool march(vec3 ro, vec3 rd, float tStart, float tEnd, int maxSteps, bool skipGlass,
           out ivec3 cell, out vec3 normal, out float t) {
    vec3 invD = 1.0 / rd;
    vec3 p = ro + rd * (tStart + 1e-4);
    cell = clamp(ivec3(floor(p)), ivec3(0), ivec3(uDims) - 1);
    ivec3 stp = ivec3(sign(rd));
    vec3 tDelta = abs(invD);
    vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - ro) * invD;
    t = tStart;
    normal = vec3(0.0);

    for (int i = 0; i < maxSteps; ++i) {
        uint v = voxelAt(cell);
        if (v != 0u && !(skipGlass && isGlass(v))) return true;
        if (tMax.x < tMax.y && tMax.x < tMax.z) {
            t = tMax.x; tMax.x += tDelta.x; cell.x += stp.x; normal = vec3(-stp.x, 0, 0);
        } else if (tMax.y < tMax.z) {
            t = tMax.y; tMax.y += tDelta.y; cell.y += stp.y; normal = vec3(0, -stp.y, 0);
        } else {
            t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; normal = vec3(0, 0, -stp.z);
        }
        if (t > tEnd || !insideGrid(cell)) return false;
    }
    return false;
}

// Normal of the box face a ray entered through (for rays that start inside a solid voxel).
vec3 entryNormal(vec3 ro, vec3 rd) {
    vec3 invD = 1.0 / rd;
    vec3 tmin = min((vec3(0.0) - ro) * invD, (uDims - ro) * invD);
    return (tmin.x > tmin.y && tmin.x > tmin.z) ? vec3(-sign(rd.x), 0, 0)
         : (tmin.y > tmin.z) ? vec3(0, -sign(rd.y), 0) : vec3(0, 0, -sign(rd.z));
}

float hash(ivec3 c) {
    uint h = uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^ uint(c.z) * 83492791u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float(h & 0xFFFFu) / 65535.0;
}

// How much light one voxel-length of glass lets through. Uses the hue of the glass color, not its
// brightness, so pale glass stays clear and strongly colored glass gives strongly colored light.
vec3 glassTransmittance(uint v) {
    vec3 c = texelFetch(uPalette, ivec2(int(v), 0), 0).rgb;
    vec3 hue = c / max(max(c.r, c.g), max(c.b, 1e-3));
    return mix(vec3(1.0), hue, 0.3) * 0.97;
}

// Shadow ray: passes through glass (multiplying T by its transmittance) and stops at the first
// opaque voxel. Returns true when blocked, with t = where the opaque voxel was entered.
// glassT = where the first glass voxel was entered, or -1 if the ray met no glass.
bool marchShadow(vec3 ro, vec3 rd, float tStart, float tEnd, int maxSteps,
                 inout vec3 T, out float t, out float glassT) {
    vec3 invD = 1.0 / rd;
    vec3 p = ro + rd * (tStart + 1e-4);
    ivec3 cell = clamp(ivec3(floor(p)), ivec3(0), ivec3(uDims) - 1);
    ivec3 stp = ivec3(sign(rd));
    vec3 tDelta = abs(invD);
    vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - ro) * invD;
    t = tStart;
    glassT = -1.0;

    for (int i = 0; i < maxSteps; ++i) {
        uint v = voxelAt(cell);
        if (v != 0u) {
            if (!isGlass(v)) return true;
            if (glassT < 0.0) glassT = t;
            // Weight by the distance travelled inside this voxel, so a slanted ray through a pane
            // gets the same tint wherever it crosses voxel boundaries.
            float tExit = min(min(tMax.x, tMax.y), tMax.z);
            T *= pow(glassTransmittance(v), vec3(max(tExit - t, 0.0)));
        }
        if (tMax.x < tMax.y && tMax.x < tMax.z) { t = tMax.x; tMax.x += tDelta.x; cell.x += stp.x; }
        else if (tMax.y < tMax.z)               { t = tMax.y; tMax.y += tDelta.y; cell.y += stp.y; }
        else                                    { t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; }
        if (t > tEnd || !insideGrid(cell)) return false;
    }
    return false;
}
