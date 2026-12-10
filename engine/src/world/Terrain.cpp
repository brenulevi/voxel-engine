#include "voxel/world/Terrain.h"
#include "voxel/world/Scene.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace voxel {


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
    obj.smoothNormals = m_s.smoothShading;
    obj.terrainRole = VoxelObject::TerrainRole::Near;
    obj.position = glm::vec3((float(tile.x * T) + float(T) * 0.5f) * vs, (float(base) + float(dims.y) * 0.5f) * vs,
                             (float(tile.y * T) + float(T) * 0.5f) * vs);
    return obj;
}

namespace {
int floorDiv(int a, int b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0); }
} // namespace

VoxelObject TerrainGenerator::generateLod(int level, glm::ivec2 coord, const std::vector<Damage>& damage) const {
    const int T = m_s.tileVoxels;             // near tile width, in near voxels
    const int F = m_s.farTileColumns;         // far tile width, in far voxels
    const int k = 1 << level;                 // near voxels per far voxel, per axis
    const float vs = m_s.voxelSize, s = vs * float(k);
    const int W = F + 2;

    auto colX = [&](int i) { return (float(coord.x * F + i) + 0.5f) * s; };
    auto colZ = [&](int j) { return (float(coord.y * F + j) + 0.5f) * s; };
    std::vector<float> hm(size_t(W) * W);
    {
        auto lock = m_map.readLock();
        for (int j = 0; j < W; ++j)
            for (int i = 0; i < W; ++i) hm[size_t(j) * W + i] = m_map.height(colX(i - 1), colZ(j - 1));
    }
    auto H = [&](int i, int j) { return hm[size_t(j + 1) * W + (i + 1)]; };

    // Column tops in far-voxel rows (rounded, so the surface stays within half a voxel of the map).
    constexpr int kNone = std::numeric_limits<int>::min();
    std::vector<int> top(size_t(F) * F, kNone);
    int minTop = std::numeric_limits<int>::max(), maxTop = std::numeric_limits<int>::min();
    for (int j = 0; j < F; ++j)
        for (int i = 0; i < F; ++i) {
            if (!m_map.contains(colX(i), colZ(j))) continue;
            const int t = int(std::floor(H(i, j) / s + 0.5f));
            top[size_t(j) * F + i] = t;
            minTop = std::min(minTop, t);
            maxTop = std::max(maxTop, t);
        }
    if (maxTop == kNone) return VoxelObject(glm::ivec3(1), s); // fully outside the map

    // Damage can dig below the heightmap's lowest point: keep the tile closed under it.
    for (const auto& d : damage) {
        const int fineBase = int(std::lround(d.position.y / vs - float(d.dims.y) * 0.5f));
        minTop = std::min(minTop, int(std::floor(float(fineBase) / float(k))));
    }
    // Only a thin skin under the lowest column: the 3D texture holds every row from base to the
    // highest column, so this decides most of a far tile's memory.
    const int skin = std::max(2, m_s.farSkinRows);
    const int base = minTop - skin;
    const glm::ivec3 dims(F, std::max(1, maxTop - base), F);
    auto at = [&](int x, int y, int z) -> size_t { return size_t(x) + size_t(F) * (size_t(y) + size_t(dims.y) * size_t(z)); };

    std::vector<uint8_t> voxels(size_t(dims.x) * dims.y * dims.z, 0);
    const int underRows = std::max(1, int(0.5f / s));
    for (int j = 0; j < F; ++j)
        for (int i = 0; i < F; ++i) {
            if (top[size_t(j) * F + i] == kNone) continue;
            const float h = H(i, j);
            const float slope = std::max(std::abs(H(i + 1, j) - H(i - 1, j)), std::abs(H(i, j + 1) - H(i, j - 1))) / (2.0f * s);
            const uint8_t surf = surfaceKind(colX(i), colZ(j), h, slope);
            const uint8_t under = (surf == Sand) ? Sand : (surf == Stone || surf == Snow) ? Stone : Dirt;
            const int rows = top[size_t(j) * F + i] - base;
            for (int y = 0; y < rows; ++y) {
                const int depth = rows - 1 - y;
                voxels[at(i, y, j)] = depth == 0 ? surf : depth <= underRows ? under : uint8_t(Stone);
            }
        }

    // Carve in the damage: a far voxel over a damaged near tile is solid if at least half of the
    // near voxels inside it are (below the near tile counts as solid ground, above it as air).
    // Far voxels bigger than a whole near tile (level > 6 at 64 voxels a tile) are left alone.
    // Both are powers of two, so a near tile covers exactly n x n far columns.
    if (k <= T)
        for (const auto& d : damage) {
            const std::vector<uint8_t>& src = *d.voxels;
            const int fineBase = int(std::lround(d.position.y / vs - float(d.dims.y) * 0.5f));
            // Near tile origin in far columns (floor division: tiles west/south of the origin have
            // negative coordinates), relative to this far tile.
            const glm::ivec2 c0(floorDiv(d.tile.x * T, k) - coord.x * F, floorDiv(d.tile.y * T, k) - coord.y * F);
            const int n = T / k; // far columns across one near tile
            for (int cj = 0; cj < n; ++cj)
                for (int ci = 0; ci < n; ++ci) {
                    const int i = c0.x + ci, j = c0.y + cj;
                    if (i < 0 || j < 0 || i >= F || j >= F || top[size_t(j) * F + i] == kNone) continue;
                    for (int y = 0; y < dims.y; ++y) {
                        const int fy0 = (base + y) * k - fineBase; // first near row inside, tile-relative
                        if (fy0 >= d.dims.y) break;                // all above the near tile: unchanged
                        if (fy0 + k <= 0) continue;                // all below it: solid ground, unchanged
                        int solid = 0, counts[8] = {};
                        for (int fz = 0; fz < k; ++fz)
                            for (int fy = 0; fy < k; ++fy)
                                for (int fx = 0; fx < k; ++fx) {
                                    const int yy = fy0 + fy;
                                    uint8_t v;
                                    if (yy < 0) v = Stone;
                                    else if (yy >= d.dims.y) v = 0;
                                    else v = src[size_t(ci * k + fx) + size_t(T) * (size_t(yy) + size_t(d.dims.y) * size_t(cj * k + fz))];
                                    if (v) { ++solid; ++counts[v & 7]; }
                                }
                        uint8_t& out = voxels[at(i, y, j)];
                        if (solid * 2 < k * k * k) { out = 0; continue; }
                        if (out == 0) out = uint8_t(std::max_element(counts + 1, counts + 8) - counts);
                    }
                }
        }

    VoxelObject obj(dims, s);
    obj.name = "terrain lod" + std::to_string(level) + " " + std::to_string(coord.x) + "," + std::to_string(coord.y);
    obj.setPalette(palette());
    obj.setData(std::move(voxels));
    obj.smoothNormals = m_s.smoothShading;
    obj.terrainRole = VoxelObject::TerrainRole::Far;
    obj.position = glm::vec3((float(coord.x * F) + float(F) * 0.5f) * s, (float(base) + float(dims.y) * 0.5f) * s,
                             (float(coord.y * F) + float(F) * 0.5f) * s);
    obj.prevPosition = obj.position;
    return obj;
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

glm::vec2 Terrain::fadeRange() const {
    // A point is surely inside a loaded tile if a tile center within nearRadius is no farther
    // than half a tile diagonal away.
    const float end = std::max(1.0f, m_settings.nearRadius - tileSize() * 0.75f);
    return {std::max(0.0f, end - m_settings.fadeWidth), end};
}

bool Terrain::tileLoaded(glm::ivec2 tile) const { return m_loaded.count(key(tile)) != 0; }

const VoxelObject* Terrain::tileObject(glm::ivec2 tile) const {
    const auto it = m_loaded.find(key(tile));
    return it == m_loaded.end() ? nullptr : it->second.object;
}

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
    m_loaded[key(tile)] = {&o, generatedSolid == 0 ? o.solidCount() : generatedSolid, o.solidCount()};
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
    m_focus = f;
    m_altitude = altitude;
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
            // Damaged since the far tiles last looked: rebuild the far tiles over it.
            if (o->solidCount() != it->second.lastSolid) {
                it->second.lastSolid = o->solidCount();
                const glm::vec2 a = glm::vec2(unkey(it->first)) * ts;
                markLodDirty(a, a + ts);
            }
            ++it;
            continue;
        }
        if (exists) {
            if (o->solidCount() != it->second.generatedSolid)
                m_edits[it->first] = {o->dims(), o->position, std::make_shared<const std::vector<uint8_t>>(o->data())};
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
            o.setData(*e->second.voxels);
            o.position = e->second.position;
            o.smoothNormals = m_settings.smoothShading;
            o.terrainRole = VoxelObject::TerrainRole::Near;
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
    m_lodObjects.clear();
    for (auto& [k, t] : m_lod)
        if (t.object && t.object->solidCount() > 0) m_lodObjects.push_back(t.object.get());
}

std::vector<TerrainGenerator::Damage> Terrain::damageFor(uint64_t k) const {
    std::vector<TerrainGenerator::Damage> out;
    if ((1 << lodLevel(k)) > m_settings.tileVoxels) return out; // far voxels bigger than a near tile
    const Box b = lodBox(k);
    const float ts = tileSize();
    auto inside = [&](glm::ivec2 t) {
        const glm::vec2 a = glm::vec2(t) * ts;
        return a.x >= b.min.x - 0.01f && a.y >= b.min.y - 0.01f && a.x + ts <= b.max.x + 0.01f && a.y + ts <= b.max.y + 0.01f;
    };
    for (const auto& [tk, e] : m_edits)
        if (inside(unkey(tk))) out.push_back({unkey(tk), e.dims, e.position, e.voxels});
    for (const auto& [tk, l] : m_loaded)
        if (l.object->solidCount() != l.generatedSolid && inside(unkey(tk)))
            out.push_back({unkey(tk), l.object->dims(), l.object->position,
                           std::make_shared<const std::vector<uint8_t>>(l.object->data())});
    return out;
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
    // Split while this level's voxels would look bigger than lodPixels: the angle one voxel spans
    // at the tile's nearest point, against the angle one pixel spans.
    const float pixelAngle = 2.0f * std::tan(m_fovY * 0.5f) / float(m_viewportHeight);
    if (level > 1 && lodVoxelSize(level) > dist * pixelAngle * m_settings.lodPixels) {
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
    int top = 1;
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

    // 2. Map edits and damage: regenerate the far tiles over them (keeping the old tile until the
    //    new one is ready), at most ten times a second.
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
        m_lodPending.emplace(k, std::async(std::launch::async, [this, level, c, damage = damageFor(k)] {
            return m_generator.generateLod(level, c, damage);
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

    // 3. Collect finished tiles.
    for (auto it = m_lodPending.begin(); it != m_lodPending.end();) {
        if (it->second.wait_for(0s) != std::future_status::ready) { ++it; continue; }
        const uint64_t k = it->first;
        auto object = std::make_unique<VoxelObject>(it->second.get());
        it = m_lodPending.erase(it);
        if (!wanted.count(k)) continue;
        LodTile tile{lodCoord(k), lodLevel(k), std::move(object)};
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
