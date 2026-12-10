#include "voxel/vehicles/NavLights.h"
#include "voxel/world/VoxelObject.h"
#include <cmath>
#include <limits>

namespace voxel {

NavLights NavLights::fromObject(const VoxelObject& o) {
    NavLights n;
    const glm::ivec3 d = o.dims();
    int minX = std::numeric_limits<int>::max(), maxX = -1, maxZ = -1;
    for (int z = 0; z < d.z; ++z)
        for (int y = 0; y < d.y; ++y)
            for (int x = 0; x < d.x; ++x)
                if (o.get({x, y, z}) != 0) {
                    minX = std::min(minX, x);
                    maxX = std::max(maxX, x);
                    maxZ = std::max(maxZ, z);
                }
    if (maxX < 0) return n;
    // Each light sits at the middle of the voxels in its extreme slice, just outside it.
    auto sliceCenter = [&](int axis, int at) {
        glm::vec3 sum(0.0f);
        int count = 0;
        for (int z = 0; z < d.z; ++z)
            for (int y = 0; y < d.y; ++y)
                for (int x = 0; x < d.x; ++x) {
                    const glm::ivec3 p(x, y, z);
                    if (p[axis] == at && o.get(p) != 0) { sum += glm::vec3(p) + 0.5f; ++count; }
                }
        return count ? sum / float(count) : glm::vec3(0.0f);
    };
    n.leftTip = sliceCenter(0, minX) - glm::vec3(0.7f, 0.0f, 0.0f);
    n.rightTip = sliceCenter(0, maxX) + glm::vec3(0.7f, 0.0f, 0.0f);
    // Tail light: the top of the rearmost slice (the rudder's trailing edge or the tail cone).
    glm::vec3 tail = sliceCenter(2, maxZ);
    for (int y = d.y - 1; y >= 0; --y) {
        bool any = false;
        for (int x = 0; x < d.x && !any; ++x) any = o.get({x, y, maxZ}) != 0;
        if (any) { tail.y = float(y) + 0.5f; break; }
    }
    n.tail = tail + glm::vec3(0.0f, 0.0f, 0.7f);
    n.valid = true;
    return n;
}

void NavLights::emit(const VoxelObject& o, float alpha, double time, std::vector<LightSprite>& sprites,
                     std::vector<PointLight>& lights) const {
    if (!valid) return;
    const glm::mat4 m = o.interpolatedLocalToWorld(alpha);
    const glm::mat3 rot(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])), glm::normalize(glm::vec3(m[2])));
    auto world = [&](glm::vec3 p) { return glm::vec3(m * glm::vec4(p, 1.0f)); };

    auto add = [&](glm::vec3 local, glm::vec3 color, float intensity, glm::vec3 dirLocal, float coneCos, float size,
                   float pointIntensity, float range) {
        LightSprite s;
        s.position = world(local);
        s.color = color;
        s.intensity = intensity;
        s.size = size;
        s.direction = glm::length(dirLocal) > 0.0f ? rot * glm::normalize(dirLocal) : glm::vec3(0.0f);
        s.coneCos = coneCos;
        sprites.push_back(s);
        PointLight p;
        p.position = s.position;
        p.color = color;
        p.intensity = pointIntensity;
        p.range = range;
        p.castShadows = false;
        lights.push_back(p);
    };

    if (navigation) {
        // Red to the left and green to the right, each from dead ahead to 110 degrees aft on its
        // side; white tail light over the 140 degrees behind. (Cones are round here: close enough.)
        const glm::vec3 red(1.0f, 0.03f, 0.02f), green(0.05f, 1.0f, 0.35f), white(1.0f, 0.95f, 0.85f);
        add(leftTip, red, navIntensity, {-1.0f, 0.0f, -0.75f}, 0.45f, 0.12f, 1.5f, 4.0f);
        add(rightTip, green, navIntensity, {1.0f, 0.0f, -0.75f}, 0.45f, 0.12f, 1.5f, 4.0f);
        add(tail, white, navIntensity * 0.8f, {0.0f, 0.0f, 1.0f}, 0.34f, 0.10f, 1.0f, 3.0f);
    }
    if (strobes && strobePeriod > 0.0f) {
        // Double flash: two 60 ms pulses 180 ms apart.
        const float t = float(std::fmod(time, double(strobePeriod)));
        const bool on = t < 0.06f || (t > 0.18f && t < 0.24f);
        if (on) {
            const glm::vec3 white(1.0f, 1.0f, 1.0f);
            const glm::vec3 out(0.25f, 0.0f, 0.0f);
            add(leftTip - out, white, strobeIntensity, {}, 0.0f, 0.15f, 25.0f, 25.0f);
            add(rightTip + out, white, strobeIntensity, {}, 0.0f, 0.15f, 25.0f, 25.0f);
        }
    }
}

} // namespace voxel
