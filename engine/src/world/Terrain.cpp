#include "voxel/world/Terrain.h"
#include "voxel/world/Scene.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace voxel {

namespace {
glm::vec3 toLinear(glm::u8vec4 c) { return glm::pow(glm::vec3(c) / 255.0f, glm::vec3(2.2f)); }
} // namespace

// --- Generator -----------------------------------------------------------------

TerrainGenerator::TerrainGenerator(const TerrainSettings& s, const TerrainMap& map)
    : m_s(s), m_map(map), m_variation(7919u) {}

Palette TerrainGenerator::palette() {
    Palette p;
    p.set(Grass,     {86, 128, 50, 255},   Material::Dirt);
    p.set(GrassDark, {76, 117, 45, 255},   Material::Dirt);
    p.set(Dirt,      {112, 84, 58, 255},   Material::Dirt);
    p.set(Stone,     {122, 120, 114, 255}, Material::Stone);
    p.set(Sand,      {196, 180, 130, 255}, Material::Dirt);
    p.set(Snow,      {236, 239, 243, 255}, Material::Dirt);
    p.set(Bedrock,   {42, 40, 38, 255},    Material::Bedrock);
    return p;
}

uint8_t TerrainGenerator::surfaceKind(float x, float z, float h, float slope) const {
    switch (m_map.paint(x, z)) {
        case TerrainPaint::Grass: return m_variation.fbm({x / 7.0f, z / 7.0f}, 2) > 0.1f ? GrassDark : Grass;
        case TerrainPaint::Dirt: return Dirt;
        case TerrainPaint::Stone: return Stone;
        case TerrainPaint::Sand: return Sand;
        case TerrainPaint::Snow: return Snow;
        default: break; // Auto
    }
    if (slope > 1.1f) return Stone;                 // cliffs
    if (h > 45.0f + m_variation.perlin({x / 40.0f, z / 40.0f}) * 6.0f) return slope < 0.8f ? Snow : Stone;
    if (h > 34.0f && slope > 0.6f) return Stone;    // rocky high ground
    if (h < -3.0f) return Sand;                     // low basins
    return m_variation.fbm({x / 7.0f, z / 7.0f}, 2) > 0.1f ? GrassDark : Grass;
}

VoxelObject TerrainGenerator::generateTile(glm::ivec2 tile) const {
    auto lock = m_map.readLock();
    const int T = m_s.tileVoxels;
    const float vs = m_s.voxelSize;
    const int W = T + 2; // one column of margin on each side, for slopes

    auto colX = [&](int i) { return (float(tile.x * T + i) + 0.5f) * vs; };
    auto colZ = [&](int k) { return (float(tile.y * T + k) + 0.5f) * vs; };
    std::vector<float> hm(size_t(W) * W);
    for (int k = 0; k < W; ++k)
        for (int i = 0; i < W; ++i) hm[size_t(k) * W + i] = m_map.height(colX(i - 1), colZ(k - 1));
    auto H = [&](int i, int k) { return hm[size_t(k + 1) * W + (i + 1)]; };

    // Column tops in absolute voxel rows: the column is solid for rows < top. -1e9: outside the map.
    constexpr int kNone = std::numeric_limits<int>::min();
    std::vector<int> top(size_t(T) * T, kNone);
    int minTop = std::numeric_limits<int>::max(), maxTop = std::numeric_limits<int>::min();
    for (int k = 0; k < T; ++k)
        for (int i = 0; i < T; ++i) {
            if (!m_map.contains(colX(i), colZ(k))) continue;
            int t = int(std::floor(H(i, k) / vs));
            top[size_t(k) * T + i] = t;
            minTop = std::min(minTop, t);
            maxTop = std::max(maxTop, t);
        }
    if (maxTop == std::numeric_limits<int>::min()) return VoxelObject(glm::ivec3(1), vs); // fully outside

    const int skin = std::max(1, int(std::round(m_s.skinDepth / vs)));
    const int base = minTop - skin - 1; // row 0 of the tile; it's bedrock
    const glm::ivec3 dims(T, maxTop - base, T);

    std::vector<uint8_t> voxels(size_t(dims.x) * dims.y * dims.z, 0);
    for (int k = 0; k < T; ++k)
        for (int i = 0; i < T; ++i) {
            if (top[size_t(k) * T + i] == kNone) continue;
            const float h = H(i, k);
            const float slope = std::max(std::abs(H(i + 1, k) - H(i - 1, k)), std::abs(H(i, k + 1) - H(i, k - 1))) / (2.0f * vs);
            const uint8_t surf = surfaceKind(colX(i), colZ(k), h, slope);
            const uint8_t under = (surf == Sand) ? Sand : (surf == Stone || surf == Snow) ? Stone : Dirt;
            const int rows = top[size_t(k) * T + i] - base;
            for (int y = 0; y < rows; ++y) {
                const int depth = rows - 1 - y; // 0 = surface voxel
                uint8_t v = depth == 0 ? surf : depth < 5 ? under : uint8_t(Stone);
                if (surf == Snow && depth == 1) v = Snow;
                if (y == 0) v = Bedrock;
                voxels[size_t(i) + size_t(T) * (size_t(y) + size_t(dims.y) * size_t(k))] = v;
            }
        }

    VoxelObject obj(dims, vs);
    obj.name = "terrain " + std::to_string(tile.x) + "," + std::to_string(tile.y);
    obj.setPalette(palette());
    obj.setData(std::move(voxels));
    obj.smoothNormals = true;
    obj.position = glm::vec3((float(tile.x * T) + float(T) * 0.5f) * vs, (float(base) + float(dims.y) * 0.5f) * vs,
                             (float(tile.y * T) + float(T) * 0.5f) * vs);
    return obj;
}

std::vector<TerrainLodVertex> TerrainGenerator::generateLod(glm::ivec2 coord, float size, int quads) const {
    auto lock = m_map.readLock();
    const int N = quads + 1, W = N + 2; // heights with a one-sample border, for normals
    const float step = size / float(quads);
    const glm::vec2 origin = glm::vec2(coord) * size;
    const glm::vec2 lo = m_map.minCorner(), hi = m_map.maxCorner();
    // Vertices are clamped to the map, so edge tiles end exactly at the map border.
    auto pos = [&](int i, int k) { return glm::clamp(origin + glm::vec2(float(i), float(k)) * step, lo, hi); };
    std::vector<float> hm(size_t(W) * W);
    for (int k = 0; k < W; ++k)
        for (int i = 0; i < W; ++i) {
            glm::vec2 p = pos(i - 1, k - 1);
            hm[size_t(k) * W + i] = m_map.height(p.x, p.y);
        }
    auto H = [&](int i, int k) { return hm[size_t(k + 1) * W + (i + 1)]; };

    const Palette pal = palette();
    // Deep enough to cover the height difference to a neighbor one level coarser.
    const float skirt = step * 1.5f + 1.0f;
    const int G = N + 2;
    std::vector<TerrainLodVertex> verts(size_t(G) * G);
    for (int gk = 0; gk < G; ++gk)
        for (int gi = 0; gi < G; ++gi) {
            const int i = glm::clamp(gi - 1, 0, N - 1), k = glm::clamp(gk - 1, 0, N - 1);
            const bool isSkirt = gi == 0 || gk == 0 || gi == G - 1 || gk == G - 1;
            const glm::vec2 p = pos(i, k);
            const float h = H(i, k);
            const float dx = H(i + 1, k) - H(i - 1, k), dz = H(i, k + 1) - H(i, k - 1);
            const float slope = std::max(std::abs(dx), std::abs(dz)) / (2.0f * step);
            TerrainLodVertex& v = verts[size_t(gk) * G + gi];
            // Slightly below the voxels, so where the two meet the voxel edge overlaps the mesh
            // instead of leaving a gap you can see the sky through.
            v.position = {p.x, h - 0.25f - (isSkirt ? skirt : 0.0f), p.y};
            v.normal = glm::normalize(glm::vec3(-dx, 2.0f * step, -dz));
            v.color = toLinear(pal.colors[surfaceKind(p.x, p.y, h, slope)]);
        }
    return verts;
}

// --- Streaming -------------------------------------------------------------------

Terrain::Terrain(std::shared_ptr<TerrainMap> map, const TerrainSettings& s)
    : m_map(std::move(map)), m_settings(s), m_generator(m_settings, *m_map) {
    m_map->takeDirty(); // everything is built fresh anyway
}

Terrain::~Terrain() {
    // Background jobs reference the generator and map; let them finish first.
    m_pending.clear();
    m_lodPending.clear();
    m_discardTiles.clear();
    m_discardLod.clear();
}

void Terrain::reset() {
    m_pending.clear(); // waits for running jobs
    m_discardTiles.clear();
    m_loaded.clear();
    m_edits.clear();
    m_stale.clear();
    m_stats = {};
}

bool Terrain::tileLoaded(glm::ivec2 tile) const { return m_loaded.count(key(tile)) != 0; }

std::vector<glm::ivec2> Terrain::loadedTiles() const {
    std::vector<glm::ivec2> out;
    out.reserve(m_loaded.size());
    for (const auto& [k, l] : m_loaded) out.push_back(unkey(k));
    return out;
}

bool Terrain::tileInMap(glm::ivec2 tile, float size) const {
    const glm::vec2 a = glm::vec2(tile) * size, b = a + size;
    const glm::vec2 lo = m_map->minCorner(), hi = m_map->maxCorner();
    return a.x < hi.x && a.y < hi.y && b.x > lo.x && b.y > lo.y;
}

void Terrain::addTile(Scene& scene, glm::ivec2 tile, VoxelObject&& object, size_t generatedSolid) {
    auto t0 = Clock::now();
    if (object.solidCount() == 0) return;
    VoxelObject& o = scene.add(std::move(object), BodyType::Static);
    m_loaded[key(tile)] = {&o, generatedSolid == 0 ? o.solidCount() : generatedSolid};
    m_stats.lastAddMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
}

void Terrain::dropFinishedDiscards() {
    using namespace std::chrono_literals;
    std::erase_if(m_discardTiles, [](auto& f) { return f.wait_for(0s) == std::future_status::ready; });
    std::erase_if(m_discardLod, [](auto& f) { return f.wait_for(0s) == std::future_status::ready; });
}

void Terrain::handleEdits(Scene& scene) {
    const auto dirty = m_map->takeDirty();
    if (dirty.empty()) return;
    const float ts = tileSize();
    const auto now = Clock::now();
    for (const auto& r : dirty) {
        // Slopes (and so materials) look one column past the edit.
        const glm::vec2 lo = r.min - m_settings.voxelSize * 2.0f, hi = r.max + m_settings.voxelSize * 2.0f;
        const glm::ivec2 t0(glm::floor(lo / ts)), t1(glm::floor(hi / ts));
        for (int z = t0.y; z <= t1.y; ++z)
            for (int x = t0.x; x <= t1.x; ++x) {
                const uint64_t k = key({x, z});
                if (auto it = m_loaded.find(k); it != m_loaded.end()) {
                    scene.remove(it->second.object);
                    m_loaded.erase(it);
                }
                if (auto it = m_pending.find(k); it != m_pending.end()) {
                    m_discardTiles.push_back(std::move(it->second));
                    m_pending.erase(it);
                }
                m_edits.erase(k); // the map changed under the damage; start fresh
                m_stale[k] = now;
            }
        m_lodEdits.push_back({lo, hi});
    }
}

void Terrain::update(Scene& scene, glm::vec3 focus) {
    using namespace std::chrono_literals;
    const float ts = tileSize();
    const glm::vec2 f(focus.x, focus.z);
    float altitude;
    {
        auto lock = m_map->readLock();
        altitude = std::max(0.0f, focus.y - m_map->height(f.x, f.y));
    }
    auto dist = [&](glm::ivec2 t) {
        const glm::vec2 d = (glm::vec2(t) + 0.5f) * ts - f;
        return std::sqrt(glm::dot(d, d) + altitude * altitude);
    };
    const float keepRadius = m_settings.nearRadius + ts; // a little hysteresis
    const auto now = Clock::now();

    dropFinishedDiscards();
    handleEdits(scene);
    std::erase_if(m_stale, [&](const auto& kv) {
        return std::chrono::duration<float>(now - kv.second).count() > m_settings.rebuildDelay;
    });

    // 1. Tiles out of range go (remembering damage); tiles that vanished from the scene are forgotten.
    for (auto it = m_loaded.begin(); it != m_loaded.end();) {
        VoxelObject* o = it->second.object;
        const bool exists = scene.contains(o);
        if (exists && dist(unkey(it->first)) <= keepRadius) {
            ++it;
            continue;
        }
        if (exists) {
            if (o->solidCount() != it->second.generatedSolid) m_edits[it->first] = {o->dims(), o->position, o->data()};
            scene.remove(o);
        }
        it = m_loaded.erase(it);
    }

    // 2. Add finished tiles, a few per frame (scene + physics setup runs on this thread).
    int added = 0;
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (it->second.wait_for(0s) != std::future_status::ready) { ++it; continue; }
        const glm::ivec2 t = unkey(it->first);
        if (dist(t) > keepRadius) { it = m_pending.erase(it); continue; }
        if (added >= m_settings.maxTilesAddedPerFrame) { ++it; continue; }
        addTile(scene, t, it->second.get(), 0);
        ++added;
        it = m_pending.erase(it);
    }

    // 3. Ask for missing tiles, nearest first.
    const int r = int(std::ceil(m_settings.nearRadius / ts)) + 1;
    const glm::ivec2 c(int(std::floor(f.x / ts)), int(std::floor(f.y / ts)));
    std::vector<std::pair<float, glm::ivec2>> want;
    for (int dz = -r; dz <= r; ++dz)
        for (int dx = -r; dx <= r; ++dx) {
            const glm::ivec2 t = c + glm::ivec2(dx, dz);
            const float d = dist(t);
            if (d > m_settings.nearRadius || !tileInMap(t, ts)) continue;
            const uint64_t k = key(t);
            if (m_loaded.count(k) || m_pending.count(k) || m_stale.count(k)) continue;
            want.push_back({d, t});
        }
    std::sort(want.begin(), want.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [d, t] : want) {
        const uint64_t k = key(t);
        if (auto e = m_edits.find(k); e != m_edits.end()) {
            if (added >= m_settings.maxTilesAddedPerFrame) continue;
            VoxelObject o(e->second.dims, m_settings.voxelSize);
            o.name = "terrain " + std::to_string(t.x) + "," + std::to_string(t.y) + " (damaged)";
            o.setPalette(TerrainGenerator::palette());
            o.setData(std::move(e->second.voxels));
            o.position = e->second.position;
            o.smoothNormals = true;
            m_edits.erase(e);
            addTile(scene, t, std::move(o), std::numeric_limits<size_t>::max());
            ++added;
            continue;
        }
        if (int(m_pending.size()) >= m_settings.maxTilesGenerating) break;
        m_pending.emplace(k, std::async(std::launch::async, [this, t] { return m_generator.generateTile(t); }));
    }

    updateLod(focus);

    m_stats.loadedTiles = int(m_loaded.size());
    m_stats.generatingTiles = int(m_pending.size());
    m_stats.editedTiles = int(m_edits.size());
    m_stats.lodTiles = int(m_lod.size());
}

Terrain::Box Terrain::lodBox(uint64_t k) const {
    const float size = lodTileSize(lodLevel(k));
    const glm::vec2 a = glm::vec2(lodCoord(k)) * size;
    return {a, a + size};
}

void Terrain::selectLod(int level, glm::ivec2 coord, glm::vec2 focus, float altitude, std::vector<uint64_t>& out) const {
    const float size = lodTileSize(level);
    if (!tileInMap(coord, size)) return;
    const glm::vec2 a = glm::vec2(coord) * size, b = a + size;
    const glm::vec2 d = glm::max(glm::max(a - focus, focus - b), glm::vec2(0.0f));
    const float dist = std::sqrt(glm::dot(d, d) + altitude * altitude);
    if (dist > m_settings.farRadius) return;
    if (level > 0 && dist < size * m_settings.lodDetail) {
        for (int z = 0; z < 2; ++z)
            for (int x = 0; x < 2; ++x) selectLod(level - 1, coord * 2 + glm::ivec2(x, z), focus, altitude, out);
        return;
    }
    out.push_back(lodKey(level, coord));
}

void Terrain::updateLod(glm::vec3 focus) {
    using namespace std::chrono_literals;
    const glm::vec2 f(focus.x, focus.z);
    float altitude;
    {
        auto lock = m_map->readLock();
        altitude = std::max(0.0f, focus.y - m_map->baseHeight(f.x, f.y));
    }

    // 1. Which tiles we want: walk the quadtree down from tiles big enough that a few cover the map.
    int top = 0;
    const glm::vec2 extent = m_map->size();
    while (top < kMaxLodLevel && lodTileSize(top) * 3.0f < std::max(extent.x, extent.y)) ++top;
    std::vector<uint64_t> want;
    {
        const float size = lodTileSize(top);
        const glm::ivec2 r0(glm::floor(m_map->minCorner() / size)), r1(glm::floor(m_map->maxCorner() / size));
        for (int z = r0.y; z <= r1.y; ++z)
            for (int x = r0.x; x <= r1.x; ++x) selectLod(top, {x, z}, f, altitude, want);
    }
    const std::unordered_set<uint64_t> wanted(want.begin(), want.end());
    auto boxDist = [&](uint64_t k) {
        const Box b = lodBox(k);
        const glm::vec2 d = glm::max(glm::max(b.min - f, f - b.max), glm::vec2(0.0f));
        return glm::length(d);
    };
    auto overlaps = [&](uint64_t a, uint64_t b) {
        const Box x = lodBox(a), y = lodBox(b);
        return x.min.x < y.max.x && y.min.x < x.max.x && x.min.y < y.max.y && y.min.y < x.max.y;
    };
    auto isReady = [&](uint64_t k) { return m_lod.count(k) || m_lodReady.count(k); };

    // 2. Map edits: regenerate the far tiles under them (keeping the old mesh until the new one
    //    is ready), at most ten times a second while brushing.
    if (!m_lodEdits.empty()) {
        for (const auto& r : m_lodEdits)
            for (auto* tiles : {&m_lod, &m_lodReady})
                for (const auto& [k, t] : *tiles) {
                    const Box b = lodBox(k);
                    if (r.min.x < b.max.x && b.min.x < r.max.x && r.min.y < b.max.y && b.min.y < r.max.y) m_lodDirty.insert(k);
                }
        m_lodEdits.clear();
    }
    auto launch = [&](uint64_t k) {
        const int level = lodLevel(k);
        const glm::ivec2 c = lodCoord(k);
        const float size = lodTileSize(level);
        m_lodPending.emplace(k, std::async(std::launch::async, [this, c, size] {
            return m_generator.generateLod(c, size, kLodQuads);
        }));
    };
    if (!m_lodDirty.empty() && std::chrono::duration<float>(Clock::now() - m_lastLodRegen).count() > 0.1f) {
        for (auto it = m_lodDirty.begin(); it != m_lodDirty.end();) {
            const uint64_t k = *it;
            if (m_lodPending.count(k)) { ++it; continue; } // wait for the running job first
            if (isReady(k) && wanted.count(k)) launch(k);
            it = m_lodDirty.erase(it);
        }
        m_lastLodRegen = Clock::now();
    }

    // 3. Collect finished meshes.
    for (auto it = m_lodPending.begin(); it != m_lodPending.end();) {
        if (it->second.wait_for(0s) != std::future_status::ready) { ++it; continue; }
        const uint64_t k = it->first;
        auto verts = it->second.get();
        it = m_lodPending.erase(it);
        if (!wanted.count(k)) continue;
        LodTile tile{lodCoord(k), lodLevel(k), m_nextLodId++, std::move(verts)};
        if (auto shown = m_lod.find(k); shown != m_lod.end()) shown->second = std::move(tile); // edited
        else m_lodReady[k] = std::move(tile);
    }
    std::erase_if(m_lodReady, [&](const auto& kv) { return !wanted.count(kv.first); });

    // 4. Swap tiles. A shown tile that's no longer wanted stays while any wanted tile over it is
    //    still generating; a ready tile waits while it's under such a tile. So the ground never
    //    has holes or doubled tiles while the detail changes.
    std::vector<uint64_t> kept;
    for (auto it = m_lod.begin(); it != m_lod.end();) {
        const uint64_t k = it->first;
        if (wanted.count(k)) { ++it; continue; }
        bool waiting = false;
        for (uint64_t w : want)
            if (!isReady(w) && overlaps(k, w)) { waiting = true; break; }
        if (waiting) {
            kept.push_back(k);
            ++it;
        } else {
            it = m_lod.erase(it);
        }
    }
    for (auto it = m_lodReady.begin(); it != m_lodReady.end();) {
        bool blocked = false;
        for (uint64_t k : kept)
            if (overlaps(k, it->first)) { blocked = true; break; }
        if (blocked) { ++it; continue; }
        m_lod.emplace(it->first, std::move(it->second));
        it = m_lodReady.erase(it);
    }

    // 5. Start the missing tiles, nearest first.
    std::vector<std::pair<float, uint64_t>> missing;
    for (uint64_t k : want)
        if (!isReady(k) && !m_lodPending.count(k)) missing.push_back({boxDist(k), k});
    std::sort(missing.begin(), missing.end());
    for (const auto& [d, k] : missing) {
        if (int(m_lodPending.size()) >= m_settings.maxLodGenerating) break;
        launch(k);
    }
    m_stats.lodGenerating = int(m_lodPending.size());
}

} // namespace voxel
