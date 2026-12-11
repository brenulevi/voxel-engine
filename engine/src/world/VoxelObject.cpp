#include "voxel/world/VoxelObject.h"
#include "voxel/render/GpuVolume.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace voxel {

Palette Palette::defaultPalette() {
    Palette p;
    p.colors[0] = {0, 0, 0, 0};
    for (int i = 1; i < 256; ++i) {
        // 8 brightness steps x 32 hues, plus a gray ramp at the end.
        float h = float((i - 1) % 32) / 32.0f;
        float v = 0.35f + 0.65f * float((i - 1) / 32) / 7.0f;
        glm::vec3 rgb = glm::clamp(glm::abs(glm::mod(h * 6.0f + glm::vec3(0, 4, 2), 6.0f) - 3.0f) - 1.0f, 0.0f, 1.0f);
        rgb = glm::mix(glm::vec3(1.0f), rgb, 0.6f) * v;
        if (i >= 224) rgb = glm::vec3(float(i - 224) / 31.0f);
        p.colors[i] = glm::u8vec4(glm::round(rgb * 255.0f), 255);
    }
    return p;
}

VoxelObject::VoxelObject(glm::ivec3 dims, float voxelSize)
    : m_dims(glm::max(dims, glm::ivec3(1))), m_voxelSize(voxelSize),
      m_voxels(size_t(m_dims.x) * m_dims.y * m_dims.z, 0), m_palette(Palette::defaultPalette()),
      m_chunkDims((m_dims + kChunkSize - 1) / kChunkSize), m_chunkFlags(size_t(chunkCount()), 0) {
    markAllDirty();
}

VoxelObject::~VoxelObject() = default;
void VoxelObject::releaseGpu() { GpuVolume::retire(std::move(m_gpu)); }
VoxelObject::VoxelObject(VoxelObject&&) noexcept = default;
VoxelObject& VoxelObject::operator=(VoxelObject&&) noexcept = default;

bool VoxelObject::inBounds(glm::ivec3 p) const {
    return p.x >= 0 && p.y >= 0 && p.z >= 0 && p.x < m_dims.x && p.y < m_dims.y && p.z < m_dims.z;
}

uint8_t VoxelObject::get(glm::ivec3 p) const { return inBounds(p) ? m_voxels[index(p)] : 0; }

void VoxelObject::set(glm::ivec3 p, uint8_t value) {
    if (!inBounds(p)) return;
    uint8_t& v = m_voxels[index(p)];
    if (v == value) return;
    if (v == 0) ++m_solidCount;
    if (value == 0) --m_solidCount;
    v = value;
    markDirty(p, p + 1);
}

void VoxelObject::setData(std::vector<uint8_t> voxels) {
    if (voxels.size() != m_voxels.size()) return;
    m_voxels = std::move(voxels);
    m_solidCount = 0;
    for (uint8_t v : m_voxels) m_solidCount += v != 0;
    markAllDirty();
}

void VoxelObject::fillBox(glm::ivec3 min, glm::ivec3 max, uint8_t value) {
    min = glm::max(min, glm::ivec3(0));
    max = glm::min(max, m_dims);
    if (glm::any(glm::greaterThanEqual(min, max))) return;
    for (int z = min.z; z < max.z; ++z)
        for (int y = min.y; y < max.y; ++y)
            for (int x = min.x; x < max.x; ++x) {
                uint8_t& v = m_voxels[index({x, y, z})];
                if (v == 0 && value != 0) ++m_solidCount;
                if (v != 0 && value == 0) --m_solidCount;
                v = value;
            }
    markDirty(min, max);
}

void VoxelObject::setPalette(const Palette& p) {
    m_palette = p;
    m_paletteDirty = true;
    ++m_contentVersion;
}

glm::mat4 VoxelObject::makeLocalToWorld(glm::vec3 position, glm::quat rotation, float voxelSize, glm::ivec3 dims) {
    glm::mat4 m = glm::translate(glm::mat4(1.0f), position);
    m *= glm::mat4_cast(rotation);
    m = glm::scale(m, glm::vec3(voxelSize));
    return glm::translate(m, -glm::vec3(dims) * 0.5f);
}

glm::mat4 VoxelObject::localToWorld() const { return makeLocalToWorld(position, rotation, m_voxelSize, m_dims); }

glm::mat4 VoxelObject::interpolatedLocalToWorld(float alpha) const {
    // At rest: the exact transform. mix/slerp between equal values still rounds differently for
    // each alpha, which would make cached shadows (and anything hashed from this) see motion.
    if (prevPosition == position && prevRotation == rotation) return makeLocalToWorld(position, rotation, m_voxelSize, m_dims);
    return makeLocalToWorld(glm::mix(prevPosition, position, alpha), glm::slerp(prevRotation, rotation, alpha),
                            m_voxelSize, m_dims);
}

glm::mat4 VoxelObject::worldToLocal() const { return glm::inverse(localToWorld()); }

std::optional<VoxelHit> VoxelObject::raycast(glm::vec3 originW, glm::vec3 dirW, float maxDistance) const {
    const glm::mat4 toLocal = worldToLocal();
    const glm::vec3 ro = glm::vec3(toLocal * glm::vec4(originW, 1.0f));
    glm::vec3 rd = glm::mat3(toLocal) * glm::normalize(dirW); // length = 1 / voxelSize
    const float localPerWorld = glm::length(rd);
    rd /= localPerWorld;
    const float maxT = maxDistance * localPerWorld;

    // Slab test against the grid box.
    const float inf = std::numeric_limits<float>::infinity();
    glm::vec3 invD;
    for (int i = 0; i < 3; ++i) invD[i] = rd[i] != 0.0f ? 1.0f / rd[i] : inf;
    glm::vec3 t0 = (glm::vec3(0.0f) - ro) * invD;
    glm::vec3 t1 = (glm::vec3(m_dims) - ro) * invD;
    glm::vec3 tminV = glm::min(t0, t1), tmaxV = glm::max(t0, t1);
    float tEnter = std::max({tminV.x, tminV.y, tminV.z, 0.0f});
    float tExit = std::min({tmaxV.x, tmaxV.y, tmaxV.z, maxT});
    if (tEnter > tExit) return std::nullopt;

    int entryAxis = tminV.x > tminV.y ? (tminV.x > tminV.z ? 0 : 2) : (tminV.y > tminV.z ? 1 : 2);
    glm::vec3 p = ro + rd * (tEnter + 1e-4f);
    glm::ivec3 cell = glm::clamp(glm::ivec3(glm::floor(p)), glm::ivec3(0), m_dims - 1);
    glm::ivec3 step(rd.x > 0 ? 1 : -1, rd.y > 0 ? 1 : -1, rd.z > 0 ? 1 : -1);
    glm::vec3 tDelta = glm::abs(invD);
    glm::vec3 tMax;
    for (int i = 0; i < 3; ++i)
        tMax[i] = rd[i] != 0.0f ? (float(cell[i] + (step[i] > 0 ? 1 : 0)) - ro[i]) * invD[i] : inf;

    glm::ivec3 normal(0);
    if (tEnter > 0.0f) normal[entryAxis] = -step[entryAxis];
    float t = tEnter;

    while (t <= tExit) {
        uint8_t v = m_voxels[index(cell)];
        if (v != 0) {
            glm::vec3 hitLocal = ro + rd * t;
            glm::vec3 hitWorld = glm::vec3(localToWorld() * glm::vec4(hitLocal, 1.0f));
            return VoxelHit{cell, normal, t / localPerWorld, hitWorld, v};
        }
        int axis = tMax.x < tMax.y ? (tMax.x < tMax.z ? 0 : 2) : (tMax.y < tMax.z ? 1 : 2);
        t = tMax[axis];
        tMax[axis] += tDelta[axis];
        cell[axis] += step[axis];
        normal = glm::ivec3(0);
        normal[axis] = -step[axis];
        if (cell[axis] < 0 || cell[axis] >= m_dims[axis]) break;
    }
    return std::nullopt;
}

int VoxelObject::carveSphere(glm::vec3 worldCenter, float radius, float strength, std::vector<RemovedVoxel>* removedOut) {
    const glm::vec3 c = glm::vec3(worldToLocal() * glm::vec4(worldCenter, 1.0f));
    // Per palette entry: squared break radius in voxels (0 = can't break).
    std::array<float, 256> breakR2{};
    float maxScale = 1.0f;
    for (int i = 1; i < 256; ++i) {
        const MaterialInfo& m = materialInfo(m_palette.materials[size_t(i)]);
        maxScale = std::max(maxScale, m.blastRadiusScale);
        float f = strength > 0.0f ? 1.0f - m.hardness / strength : 0.0f; // fraction of the radius that breaks
        float rb = std::max(f, 0.0f) * radius * m.blastRadiusScale / m_voxelSize;
        breakR2[size_t(i)] = rb * rb;
    }
    const float r = radius * maxScale / m_voxelSize;
    glm::ivec3 min = glm::max(glm::ivec3(glm::floor(c - r)), glm::ivec3(0));
    glm::ivec3 max = glm::min(glm::ivec3(glm::ceil(c + r)) + 1, m_dims);
    int removed = 0;
    for (int z = min.z; z < max.z; ++z)
        for (int y = min.y; y < max.y; ++y)
            for (int x = min.x; x < max.x; ++x) {
                glm::vec3 d = glm::vec3(x, y, z) + 0.5f - c;
                uint8_t& v = m_voxels[index({x, y, z})];
                if (v != 0 && glm::dot(d, d) <= breakR2[v]) {
                    if (removedOut) removedOut->push_back({{x, y, z}, v});
                    v = 0;
                    ++removed;
                }
            }
    if (removed) {
        m_solidCount -= size_t(removed);
        markDirty(min, max);
    }
    return removed;
}

glm::ivec3 VoxelObject::chunkCoord(int index) const {
    return {index % m_chunkDims.x, (index / m_chunkDims.x) % m_chunkDims.y, index / (m_chunkDims.x * m_chunkDims.y)};
}

void VoxelObject::markDirty(glm::ivec3 min, glm::ivec3 max) {
    if (glm::any(glm::greaterThanEqual(min, max))) return;
    ++m_contentVersion;
    // Chunk range touched by voxels [min, max).
    glm::ivec3 c0 = glm::max(min / kChunkSize, glm::ivec3(0));
    glm::ivec3 c1 = glm::min((max - 1) / kChunkSize, m_chunkDims - 1);
    for (int z = c0.z; z <= c1.z; ++z)
        for (int y = c0.y; y <= c1.y; ++y)
            for (int x = c0.x; x <= c1.x; ++x) {
                int i = chunkIndex({x, y, z});
                uint8_t& f = m_chunkFlags[size_t(i)];
                if (!(f & 1)) m_renderDirty.push_back(i);
                if (!(f & 2)) m_collisionDirty.push_back(i);
                f |= 3;
            }
}

void VoxelObject::markAllDirty() { markDirty(glm::ivec3(0), m_dims); }

void VoxelObject::clearDirty() {
    for (int i : m_renderDirty) m_chunkFlags[size_t(i)] &= uint8_t(~1);
    m_renderDirty.clear();
    m_paletteDirty = false;
}

std::vector<int> VoxelObject::takeCollisionDirtyChunks() {
    for (int i : m_collisionDirty) m_chunkFlags[size_t(i)] &= uint8_t(~2);
    return std::exchange(m_collisionDirty, {});
}

} // namespace voxel
