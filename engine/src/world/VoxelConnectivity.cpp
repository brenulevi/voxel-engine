#include "voxel/world/VoxelConnectivity.h"
#include "voxel/world/VoxelObject.h"
#include <limits>
#include <numeric>

namespace voxel {
namespace {

constexpr int N = VoxelObject::kChunkSize;
inline int localIndex(glm::ivec3 p) { return p.x + N * (p.y + N * p.z); }

struct UnionFind {
    std::vector<uint32_t> parent;
    explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }
    uint32_t find(uint32_t a) {
        while (parent[a] != a) a = parent[a] = parent[parent[a]];
        return a;
    }
    void unite(uint32_t a, uint32_t b) {
        a = find(a);
        b = find(b);
        if (a != b) parent[std::max(a, b)] = std::min(a, b);
    }
};

} // namespace

uint16_t VoxelConnectivity::label(int chunk, glm::ivec3 local) const {
    return m_chunks[size_t(chunk)].labels[size_t(localIndex(local))];
}

void VoxelConnectivity::rebuild(const VoxelObject& o, const std::vector<int>& chunks) {
    if (int(m_chunks.size()) != o.chunkCount()) {
        m_chunks.assign(size_t(o.chunkCount()), {});
        for (int i = 0; i < o.chunkCount(); ++i) labelChunk(o, i);
        return;
    }
    for (int c : chunks) labelChunk(o, c);
}

void VoxelConnectivity::labelChunk(const VoxelObject& o, int ci) {
    Chunk& chunk = m_chunks[size_t(ci)];
    chunk.labels.assign(size_t(N * N * N), 0);
    chunk.components.clear();

    const glm::ivec3 base = o.chunkMin(ci);
    const glm::ivec3 size = o.chunkMax(ci) - base;
    static const glm::ivec3 kDirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    std::vector<glm::ivec3> stack;
    // Fluids (water) hold nothing up and never break off: they count as empty here.
    const Palette& pal = o.palette();
    auto solid = [&](glm::ivec3 g) {
        const uint8_t v = o.get(g);
        return v != 0 && !isFluid(pal.materials[v]);
    };

    for (int z = 0; z < size.z; ++z)
        for (int y = 0; y < size.y; ++y)
            for (int x = 0; x < size.x; ++x) {
                glm::ivec3 p0(x, y, z);
                if (chunk.labels[size_t(localIndex(p0))] || !solid(base + p0)) continue;
                if (chunk.components.size() >= 0xFFFE) return; // can't happen with 16^3, but be safe
                const uint16_t id = uint16_t(chunk.components.size() + 1);
                Component comp;
                comp.min = glm::ivec3(std::numeric_limits<int>::max());
                comp.max = glm::ivec3(std::numeric_limits<int>::min());
                chunk.labels[size_t(localIndex(p0))] = id;
                stack.push_back(p0);
                while (!stack.empty()) {
                    glm::ivec3 p = stack.back();
                    stack.pop_back();
                    glm::ivec3 g = base + p;
                    ++comp.count;
                    comp.min = glm::min(comp.min, g);
                    comp.max = glm::max(comp.max, g);
                    if (g.y == 0) comp.anchored = true;
                    for (const auto& d : kDirs) {
                        glm::ivec3 q = p + d;
                        if (glm::any(glm::lessThan(q, glm::ivec3(0))) || glm::any(glm::greaterThanEqual(q, size))) continue;
                        uint16_t& l = chunk.labels[size_t(localIndex(q))];
                        if (!l && solid(base + q)) {
                            l = id;
                            stack.push_back(q);
                        }
                    }
                }
                chunk.components.push_back(comp);
            }
}

std::vector<VoxelConnectivity::Island> VoxelConnectivity::islands(const VoxelObject& o) const {
    // One union-find node per (chunk, component).
    std::vector<uint32_t> offset(m_chunks.size() + 1, 0);
    for (size_t i = 0; i < m_chunks.size(); ++i) offset[i + 1] = offset[i] + uint32_t(m_chunks[i].components.size());
    UnionFind uf(offset.back());

    // Stitch across the +X, +Y, +Z face of every chunk.
    const glm::ivec3 cd = o.chunkDims();
    for (int ci = 0; ci < int(m_chunks.size()); ++ci) {
        const glm::ivec3 c = o.chunkCoord(ci);
        const Chunk& a = m_chunks[size_t(ci)];
        if (a.components.empty()) continue;
        for (int axis = 0; axis < 3; ++axis) {
            if (c[axis] + 1 >= cd[axis]) continue;
            glm::ivec3 nc = c;
            nc[axis] += 1;
            const int ni = o.chunkIndex(nc);
            const Chunk& b = m_chunks[size_t(ni)];
            if (b.components.empty()) continue;
            const glm::ivec3 bsize = o.chunkMax(ni) - o.chunkMin(ni);
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (int j = 0; j < bsize[v]; ++j)
                for (int i = 0; i < bsize[u]; ++i) {
                    glm::ivec3 pa(0), pb(0);
                    pa[axis] = N - 1; // a is never the last chunk on this axis, so it's full size
                    pa[u] = pb[u] = i;
                    pa[v] = pb[v] = j;
                    uint16_t la = a.labels[size_t(localIndex(pa))];
                    uint16_t lb = b.labels[size_t(localIndex(pb))];
                    if (la && lb) uf.unite(offset[size_t(ci)] + la - 1, offset[size_t(ni)] + lb - 1);
                }
        }
    }

    std::vector<Island> result;
    std::vector<int32_t> rootToIsland(offset.back(), -1);
    for (int ci = 0; ci < int(m_chunks.size()); ++ci)
        for (size_t k = 0; k < m_chunks[size_t(ci)].components.size(); ++k) {
            const Component& comp = m_chunks[size_t(ci)].components[k];
            uint32_t root = uf.find(offset[size_t(ci)] + uint32_t(k));
            int32_t& isl = rootToIsland[root];
            if (isl < 0) {
                isl = int32_t(result.size());
                Island n;
                n.min = comp.min;
                n.max = comp.max;
                result.push_back(n);
            }
            Island& island = result[size_t(isl)];
            island.parts.emplace_back(ci, uint16_t(k + 1));
            island.min = glm::min(island.min, comp.min);
            island.max = glm::max(island.max, comp.max);
            island.count += comp.count;
            island.anchored = island.anchored || comp.anchored;
        }
    return result;
}

} // namespace voxel
