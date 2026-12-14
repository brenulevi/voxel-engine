#include "voxel/world/Terrain.h"
#include "voxel/world/Scene.h"
#include "voxel/render/VoxelRenderer.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace voxel {


// --- Generator -----------------------------------------------------------------

TerrainGenerator::TerrainGenerator(const TerrainSettings& s, const TerrainMap& map) : m_s(s), m_map(map) {}

void TerrainGenerator::sampleColumns(int W, const std::function<glm::vec2(int, int)>& pos, std::vector<float>& h,
                                     std::vector<float>& level, std::vector<float>& raised) const {
    const bool water = m_map.style().water() != 0;
    h.resize(size_t(W) * W);
    level.assign(size_t(W) * W, TerrainMap::kNoWater);
    raised.assign(size_t(W) * W, 0.0f);
    for (int k = 0; k < W; ++k)
        for (int i = 0; i < W; ++i) {
            const glm::vec2 p = pos(i, k);
            const size_t c = size_t(k) * W + i;
            h[c] = m_map.height(p.x, p.y);
            if (!water) continue;
            level[c] = m_map.waterLevel(p.x, p.y);
            if (m_s.maxWaterDepth > 0.0f && level[c] - h[c] > m_s.maxWaterDepth) {
                raised[c] = level[c] - m_s.maxWaterDepth - h[c];
                h[c] += raised[c];
            }
        }
}

bool TerrainGenerator::inside(float x, float z) const {
    const glm::vec2 lo = m_map.minCorner() - m_s.beyondMap, hi = m_map.maxCorner() + m_s.beyondMap;
    return x >= lo.x && z >= lo.y && x <= hi.x && z <= hi.y;
}

VoxelObject TerrainGenerator::generateTile(glm::ivec2 tile) const {
    auto lock = m_map.readLock();
    const int T = m_s.tileVoxels;
    const float vs = m_s.voxelSize;
    const int W = T + 2; // one column of margin on each side, for slopes

    auto colX = [&](int i) { return (float(tile.x * T + i) + 0.5f) * vs; };
    auto colZ = [&](int k) { return (float(tile.y * T + k) + 0.5f) * vs; };
    std::vector<float> hm, lv, raised;
    sampleColumns(W, [&](int i, int k) { return glm::vec2(colX(i - 1), colZ(k - 1)); }, hm, lv, raised);
    auto H = [&](int i, int k) { return hm[size_t(k + 1) * W + (i + 1)]; };
    auto at1 = [&](int i, int k) { return size_t(k + 1) * W + (i + 1); };

    // Column tops in absolute voxel rows: the column is solid for rows < top, and water up to
    // waterTop where the map's water is above the ground. kNone: outside the map.
    constexpr int kNone = std::numeric_limits<int>::min();
    const uint8_t waterVoxel = m_map.style().water();
    std::vector<int> top(size_t(T) * T, kNone), waterTop(size_t(T) * T, kNone);
    std::vector<float> level(size_t(T) * T, TerrainMap::kNoWater);
    int minTop = std::numeric_limits<int>::max(), maxTop = std::numeric_limits<int>::min();
    for (int k = 0; k < T; ++k)
        for (int i = 0; i < T; ++i) {
            if (!inside(colX(i), colZ(k))) continue;
            const size_t c = size_t(k) * T + i;
            int t = int(std::floor(H(i, k) / vs));
            top[c] = waterTop[c] = t;
            if (waterVoxel) {
                level[c] = lv[at1(i, k)];
                waterTop[c] = std::max(t, int(std::floor(level[c] / vs)));
            }
            minTop = std::min(minTop, t);
            maxTop = std::max(maxTop, waterTop[c]);
        }
    if (maxTop == std::numeric_limits<int>::min()) return VoxelObject(glm::ivec3(1), vs); // fully outside

    const int skin = std::max(1, int(std::round(m_s.skinDepth / vs)));
    const int base = minTop - skin - 1; // row 0 of the tile; it's bedrock
    const glm::ivec3 dims(T, maxTop - base, T);

    const TerrainStyle& style = m_map.style();
    std::vector<uint8_t> voxels(size_t(dims.x) * dims.y * dims.z, 0), column(size_t(dims.y));
    bool anyWater = false;
    int waterRows = 0;
    for (int k = 0; k < T; ++k)
        for (int i = 0; i < T; ++i) {
            if (top[size_t(k) * T + i] == kNone) continue;
            const float h = H(i, k);
            const float slope = std::max(std::abs(H(i + 1, k) - H(i - 1, k)), std::abs(H(i, k + 1) - H(i, k - 1))) / (2.0f * vs);
            const size_t c = size_t(k) * T + i;
            const int rows = top[c] - base;
            TerrainColumn col{colX(i), colZ(k), h, slope, level[c], m_map.paint(colX(i), colZ(k)), 0, vs};
            col.depthBelow = raised[at1(i, k)];
            style.fillColumn(col, column.data(), rows);
            for (int y = 0; y < rows; ++y) {
                const int depth = rows - 1 - y; // 0 = surface voxel
                const uint8_t v = y == 0 ? style.bedrock() : column[size_t(depth)];
                voxels[size_t(i) + size_t(T) * (size_t(y) + size_t(dims.y) * size_t(k))] = v;
            }
            const uint8_t wv = waterTop[c] - base > rows ? style.water(col) : 0;
            for (int y = rows; y < waterTop[c] - base; ++y) {
                voxels[size_t(i) + size_t(T) * (size_t(y) + size_t(dims.y) * size_t(k))] = wv;
                anyWater = true;
                waterRows = std::max(waterRows, y + 1);
            }
        }

    VoxelObject obj(dims, vs);
    obj.name = "terrain " + std::to_string(tile.x) + "," + std::to_string(tile.y);
    obj.setPalette(style.palette());
    obj.setData(std::move(voxels));
    obj.smoothNormals = m_s.smoothShading;
    obj.terrainRole = VoxelObject::TerrainRole::Near;
    obj.mayHaveGlass = anyWater;
    obj.glassTop = anyWater ? waterRows : -1;
    obj.position = glm::vec3((float(tile.x * T) + float(T) * 0.5f) * vs, (float(base) + float(dims.y) * 0.5f) * vs,
                             (float(tile.y * T) + float(T) * 0.5f) * vs);
    return obj;
}

namespace {
int floorDiv(int a, int b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0); }
} // namespace

VoxelObject TerrainGenerator::generateLod(int lodLevel, glm::ivec2 coord, const std::vector<Damage>& damage) const {
    const int T = m_s.tileVoxels;             // near tile width, in near voxels
    const int F = m_s.farTileColumns;         // far tile width, in far voxels
    const int k = 1 << lodLevel;                 // near voxels per far voxel, per axis
    const float vs = m_s.voxelSize, s = vs * float(k);
    const int W = F + 2;

    auto colX = [&](int i) { return (float(coord.x * F + i) + 0.5f) * s; };
    auto colZ = [&](int j) { return (float(coord.y * F + j) + 0.5f) * s; };
    std::vector<float> hm, lv, raised;
    {
        auto lock = m_map.readLock();
        sampleColumns(W, [&](int i, int j) { return glm::vec2(colX(i - 1), colZ(j - 1)); }, hm, lv, raised);
    }
    auto H = [&](int i, int j) { return hm[size_t(j + 1) * W + (i + 1)]; };
    auto at1 = [&](int i, int j) { return size_t(j + 1) * W + (i + 1); };

    // Column tops in far-voxel rows (rounded, so the surface stays within half a voxel of the map).
    constexpr int kNone = std::numeric_limits<int>::min();
    const uint8_t waterVoxel = m_map.style().water();
    std::vector<int> top(size_t(F) * F, kNone), waterTop(size_t(F) * F, kNone);
    std::vector<float> level(size_t(F) * F, TerrainMap::kNoWater);
    int minTop = std::numeric_limits<int>::max(), maxTop = std::numeric_limits<int>::min();
    for (int j = 0; j < F; ++j)
        for (int i = 0; i < F; ++i) {
            if (!inside(colX(i), colZ(j))) continue;
            const size_t c = size_t(j) * F + i;
            const int t = int(std::floor(H(i, j) / s + 0.5f));
            top[c] = waterTop[c] = t;
            if (waterVoxel) {
                level[c] = lv[at1(i, j)];
                waterTop[c] = std::max(t, int(std::floor(level[c] / s + 0.5f)));
                // Big far voxels can round shallow (or depth-capped) water away: keep at least one
                // water row over wet ground, with the floor one voxel under the surface.
                if (waterTop[c] <= t && (raised[at1(i, j)] > 0.0f || level[c] - H(i, j) >= 0.5f * s)) top[c] = waterTop[c] - 1;
            }
            minTop = std::min(minTop, top[c]);
            maxTop = std::max(maxTop, waterTop[c]);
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

    const TerrainStyle& style = m_map.style();
    const Palette palette = style.palette();
    const bool opaqueWater = m_s.opaqueWaterLevel > 0 && lodLevel >= m_s.opaqueWaterLevel;
    std::vector<uint8_t> voxels(size_t(dims.x) * dims.y * dims.z, 0), column(size_t(dims.y));
    bool anyWater = false;
    int waterRows = 0; // rows up to the highest water surface
    {
        auto lock = m_map.readLock(); // paint
        for (int j = 0; j < F; ++j)
            for (int i = 0; i < F; ++i) {
                if (top[size_t(j) * F + i] == kNone) continue;
                const float h = H(i, j);
                const float slope = std::max(std::abs(H(i + 1, j) - H(i - 1, j)), std::abs(H(i, j + 1) - H(i, j - 1))) / (2.0f * s);
                const size_t c = size_t(j) * F + i;
                const int rows = top[c] - base;
                TerrainColumn col{colX(i), colZ(j), h, slope, level[c], m_map.paint(colX(i), colZ(j)), lodLevel, s};
                col.depthBelow = raised[at1(i, j)];
                style.fillColumn(col, column.data(), rows);
                for (int y = 0; y < rows; ++y) voxels[at(i, y, j)] = column[size_t(rows - 1 - y)];
                if (waterTop[c] - base <= rows) continue;
                // Far enough away, water is drawn opaque (the style's far water voxel): no see-through pass.
                const uint8_t wv = opaqueWater ? style.farWater(col) : style.water(col);
                for (int y = rows; y < waterTop[c] - base; ++y) voxels[at(i, y, j)] = wv;
                anyWater = anyWater || palette.materials[wv] == Material::Water;
                waterRows = std::max(waterRows, waterTop[c] - base);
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
                                    if (yy < 0) v = style.fill();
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
    obj.name = "terrain lod" + std::to_string(lodLevel) + " " + std::to_string(coord.x) + "," + std::to_string(coord.y);
    obj.setPalette(style.palette());
    obj.setData(std::move(voxels));
    obj.smoothNormals = m_s.smoothShading;
    obj.terrainRole = VoxelObject::TerrainRole::Far;
    obj.mayHaveGlass = anyWater;
    obj.glassTop = anyWater ? waterRows : -1;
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
    m_ready.clear();
    m_lodPending.clear();
    m_discardTiles.clear();
    m_discardLod.clear();
    m_discardObjects.clear();
}

void Terrain::addCrater(glm::vec3 center, float radius, float strength) {
    std::lock_guard lock(m_craterMutex);
    m_craters.push_back({center, radius, strength});
}

size_t Terrain::craterCount() const {
    std::lock_guard lock(m_craterMutex);
    return m_craters.size();
}

size_t Terrain::carveCraters(VoxelObject& o, size_t first) const {
    std::vector<Crater> list;
    {
        std::lock_guard lock(m_craterMutex);
        if (first >= m_craters.size()) return m_craters.size();
        list.assign(m_craters.begin() + long(first), m_craters.end());
        first += list.size();
    }
    const glm::vec3 half = o.worldSize() * 0.5f; // tiles are axis aligned, position = grid center
    for (const Crater& c : list) {
        const glm::vec3 d = glm::max(glm::abs(c.center - o.position) - half, glm::vec3(0.0f));
        const float reach = c.radius * 2.0f; // glass shatters out to twice the radius
        if (glm::dot(d, d) <= reach * reach) o.carveSphere(c.center, c.radius, c.strength);
    }
    return first;
}

void Terrain::reset() {
    m_pending.clear(); // waits for running jobs
    {
        std::lock_guard lock(m_craterMutex);
        m_craters.clear();
    }
    m_discardTiles.clear();
    m_ready.clear();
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
    const glm::vec2 lo = m_map->minCorner() - m_settings.beyondMap, hi = m_map->maxCorner() + m_settings.beyondMap;
    return a.x < hi.x && a.y < hi.y && b.x > lo.x && b.y > lo.y;
}

// On the worker that made the tile (ahead = true): everything that doesn't need the scene or GL.
void Terrain::prepareTile(TileResult& r, bool ahead) const {
    if (!ahead || r.object.solidCount() == 0) return;
    const auto t0 = Clock::now();
    VoxelObject& o = r.object;
    o.connectivity.rebuild(o, o.takeCollisionDirtyChunks()); // Scene::add then finds nothing left to label
    r.shape = PhysicsWorld::buildVoxelShape(o);
    VoxelRenderer::prepare(o);
    r.prepareMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
}

void Terrain::addTile(Scene& scene, glm::ivec2 tile, TileResult&& r) {
    auto t0 = Clock::now();
    if (r.object.solidCount() == 0) return;
    VoxelObject& o = scene.add(std::move(r.object), BodyType::Static, r.shape);
    m_loaded[key(tile)] = {&o, r.generatedSolid == 0 ? o.solidCount() : r.generatedSolid, o.solidCount()};
    carveCraters(o, r.craters); // blasts while it was being made (the scene splits and refills it as usual)
    const float ms = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
    m_stats.lastAddMs = ms;
    m_stats.addMs += ms;
    m_stats.addConnectivityMs += scene.stats().lastAddConnectivityMs;
    m_stats.addBodyMs += scene.stats().lastAddBodyMs;
    m_stats.workerGenMs = r.genMs;
    m_stats.workerPrepareMs = r.prepareMs;
    ++m_stats.tilesAdded;
}

void Terrain::dropFinishedDiscards() {
    using namespace std::chrono_literals;
    std::erase_if(m_discardTiles, [](auto& f) { return f.wait_for(0s) == std::future_status::ready; });
    std::erase_if(m_discardLod, [](auto& f) { return f.wait_for(0s) == std::future_status::ready; });
    std::erase_if(m_discardObjects, [](auto& f) { return f.wait_for(0s) == std::future_status::ready; });
}

void Terrain::discardLater(std::unique_ptr<VoxelObject> object, std::shared_ptr<void> physicsShape) {
    if (!object && !physicsShape) return;
    const auto t0 = Clock::now();
    if (object) object->releaseGpu();
    m_stats.gpuReleaseMs += std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
    m_discardObjects.push_back(std::async(std::launch::async, [o = std::move(object), s = std::move(physicsShape)]() mutable {
        o.reset();
        s.reset();
    }));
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
    const auto tUpdate = Clock::now();
    const float ts = tileSize();
    const glm::vec2 f(focus.x, focus.z);
    float altitude;
    {
        auto lock = m_map->readLock();
        altitude = std::max(0.0f, focus.y - m_map->height(f.x, f.y));
    }
    m_focus = f;
    m_altitude = altitude;
    const auto now = Clock::now();
    m_stats.tilesAdded = m_stats.tilesRemoved = 0;
    m_stats.addMs = m_stats.addConnectivityMs = m_stats.addBodyMs = m_stats.removeMs = m_stats.lodMs = 0.0f;
    m_stats.lodSelectMs = m_stats.lodSwapMs = m_stats.lodLaunchMs = m_stats.gpuReleaseMs = 0.0f;

    // Focus velocity, smoothed, for prefetching ahead. A jump (teleport) resets it.
    if (m_haveFocus) {
        const float dt = std::chrono::duration<float>(now - m_prevTime).count();
        const glm::vec2 step = f - m_prevFocus;
        if (glm::length(step) > 50.0f) m_velocity = glm::vec2(0.0f);
        else if (dt > 1e-4f) m_velocity = glm::mix(m_velocity, step / dt, std::min(1.0f, dt * 4.0f));
    }
    m_prevFocus = f;
    m_prevTime = now;
    m_haveFocus = true;
    m_stats.velocity = m_velocity;
    // Where the focus will be in prefetchSeconds (at most half the near radius away).
    glm::vec2 ahead = m_velocity * std::max(m_settings.prefetchSeconds, 0.0f);
    if (glm::length(ahead) > m_settings.nearRadius * 0.5f) ahead *= m_settings.nearRadius * 0.5f / glm::length(ahead);
    const glm::vec2 fAhead = f + ahead;
    const bool prefetch = glm::dot(ahead, ahead) > 0.25f; // moving at least 0.5 m in that time

    auto distTo = [&](glm::ivec2 t, glm::vec2 p) {
        const glm::vec2 d = (glm::vec2(t) + 0.5f) * ts - p;
        return std::sqrt(glm::dot(d, d) + altitude * altitude);
    };
    auto dist = [&](glm::ivec2 t) { return distTo(t, f); };
    auto wantedAhead = [&](glm::ivec2 t) { return prefetch && distTo(t, fAhead) <= m_settings.nearRadius; };
    const float keepRadius = m_settings.nearRadius + ts; // a little hysteresis

    dropFinishedDiscards();
    handleEdits(scene);
    std::erase_if(m_stale, [&](const auto& kv) {
        return std::chrono::duration<float>(now - kv.second).count() > m_settings.rebuildDelay;
    });

    // 1. Tiles out of range go (remembering damage); tiles that vanished from the scene are forgotten.
    {
        const auto t0 = Clock::now();
        for (auto it = m_loaded.begin(); it != m_loaded.end();) {
            VoxelObject* o = it->second.object;
            const bool exists = scene.contains(o);
            if (exists && dist(unkey(it->first)) <= keepRadius) {
                // Damaged since the far tiles last looked: rebuild the far tiles over it.
                if (o->solidCount() != it->second.lastSolid) {
                    if (o->solidCount() < it->second.lastSolid) refillWater(*o);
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
                std::shared_ptr<void> shape;
                auto owned = scene.release(o, &shape);
                discardLater(std::move(owned), std::move(shape));
                ++m_stats.tilesRemoved;
            }
            it = m_loaded.erase(it);
        }
        m_stats.removeMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
    }

    // 2. Finished jobs move to the ready pool; ready tiles nobody wants any more are dropped.
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (it->second.wait_for(0s) != std::future_status::ready) { ++it; continue; }
        m_ready.insert_or_assign(it->first, it->second.get());
        it = m_pending.erase(it);
    }
    std::erase_if(m_ready, [&](const auto& kv) {
        const glm::ivec2 t = unkey(kv.first);
        return dist(t) > keepRadius && !wantedAhead(t);
    });

    // 3. Add ready tiles that are within range, nearest first: up to addBudgetMs of main-thread time
    //    (at least one tile a frame), or maxTilesAddedPerFrame tiles when there's no budget.
    {
        std::vector<std::pair<float, uint64_t>> due;
        for (const auto& [k, r] : m_ready) {
            const float d = dist(unkey(k));
            if (d <= m_settings.nearRadius) due.push_back({d, k});
        }
        std::sort(due.begin(), due.end());
        const auto start = Clock::now();
        int added = 0;
        for (const auto& [d, k] : due) {
            if (m_settings.addBudgetMs > 0.0f) {
                if (added > 0 && std::chrono::duration<float, std::milli>(Clock::now() - start).count() >= m_settings.addBudgetMs) break;
            } else if (added >= m_settings.maxTilesAddedPerFrame) {
                break;
            }
            auto it = m_ready.find(k);
            addTile(scene, unkey(k), std::move(it->second));
            m_ready.erase(it);
            ++added;
        }
    }

    // 4. Ask for missing tiles: those within range, nearest first, then those where the focus is going.
    const int r = int(std::ceil((m_settings.nearRadius + glm::length(ahead)) / ts)) + 1;
    const glm::ivec2 c(int(std::floor(f.x / ts)), int(std::floor(f.y / ts)));
    std::vector<std::pair<float, glm::ivec2>> want;
    int aheadOnly = 0;
    for (int dz = -r; dz <= r; ++dz)
        for (int dx = -r; dx <= r; ++dx) {
            const glm::ivec2 t = c + glm::ivec2(dx, dz);
            const float d = dist(t);
            const bool inRange = d <= m_settings.nearRadius;
            if ((!inRange && !wantedAhead(t)) || !tileInMap(t, ts)) continue;
            const uint64_t k = key(t);
            if (m_loaded.count(k) || m_pending.count(k) || m_ready.count(k) || m_stale.count(k)) continue;
            aheadOnly += inRange ? 0 : 1;
            want.push_back({d, t});
        }
    std::sort(want.begin(), want.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const bool ahead2 = m_settings.prepareInBackground; // do the add work on the worker too
    for (const auto& [d, t] : want) {
        if (int(m_pending.size()) >= m_settings.maxTilesGenerating) break;
        const uint64_t k = key(t);
        if (auto e = m_edits.find(k); e != m_edits.end()) {
            // A damaged tile coming back: rebuilt from its remembered voxels, also in the background.
            Edited ed = e->second;
            m_edits.erase(e);
            const float vs = m_settings.voxelSize;
            const bool smooth = m_settings.smoothShading;
            m_pending.emplace(k, std::async(std::launch::async, [this, t, ed, vs, smooth, ahead2] {
                const auto t0 = Clock::now();
                TileResult res;
                res.object = VoxelObject(ed.dims, vs);
                VoxelObject& o = res.object;
                o.name = "terrain " + std::to_string(t.x) + "," + std::to_string(t.y) + " (damaged)";
                o.setPalette(m_map->style().palette());
                o.setData(*ed.voxels);
                o.position = ed.position;
                o.smoothNormals = smooth;
                o.terrainRole = VoxelObject::TerrainRole::Near;
                res.generatedSolid = std::numeric_limits<size_t>::max();
                res.craters = carveCraters(o, 0); // ones made since it was remembered (the rest change nothing)
                res.genMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
                prepareTile(res, ahead2);
                return res;
            }));
            continue;
        }
        m_pending.emplace(k, std::async(std::launch::async, [this, t, ahead2] {
            const auto t0 = Clock::now();
            TileResult res;
            res.object = m_generator.generateTile(t);
            const size_t solid = res.object.solidCount();
            res.craters = carveCraters(res.object, 0);
            if (res.object.solidCount() != solid) {
                res.generatedSolid = solid; // counts as damaged: remembered, and shown by the far tiles
                refillWater(res.object);
            }
            res.genMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
            prepareTile(res, ahead2);
            return res;
        }));
    }

    {
        const auto t0 = Clock::now();
        updateLod(focus);
        m_stats.lodMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
    }

    m_stats.loadedTiles = int(m_loaded.size());
    m_stats.generatingTiles = int(m_pending.size());
    m_stats.readyTiles = int(m_ready.size());
    m_stats.prefetching = aheadOnly;
    m_stats.editedTiles = int(m_edits.size());
    m_stats.lodTiles = int(m_lod.size());
    m_lodObjects.clear();
    for (auto& [k, t] : m_lod)
        if (t.object && t.object->solidCount() > 0) m_lodObjects.push_back(t.object.get());
    m_lodStaged.clear();
    for (auto* tiles : {&m_lodReady, &m_lodReplace})
        for (auto& [k, t] : *tiles)
            if (t.object && t.object->solidCount() > 0 && !t.object->onGpu()) m_lodStaged.push_back(t.object.get());
    m_stats.lodStaged = int(m_lodStaged.size());
    m_stats.updateMs = std::chrono::duration<float, std::milli>(Clock::now() - tUpdate).count();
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

void Terrain::refillWater(VoxelObject& o) {
    uint8_t water = m_map->style().water();
    if (!water || !m_map->hasWater()) return;
    // Refill with the water the column already has (the style may use several water entries:
    // sea with waves, calm ponds), else the style's default.
    const Palette& pal = o.palette();
    auto columnWater = [&](int x, int z, uint8_t fallback) {
        for (int y = o.dims().y - 1; y > 0; --y) {
            const uint8_t v = o.get({x, y, z});
            if (v && pal.materials[v] == Material::Water) return v;
        }
        return fallback;
    };
    const float vs = o.voxelSize();
    const glm::ivec3 d = o.dims();
    const glm::vec3 lo = o.position - o.worldSize() * 0.5f;
    const int base = int(std::lround(lo.y / vs));
    auto lock = m_map->readLock();
    for (int z = 0; z < d.z; ++z)
        for (int x = 0; x < d.x; ++x) {
            const float level = m_map->waterLevel(lo.x + (float(x) + 0.5f) * vs, lo.z + (float(z) + 0.5f) * vs);
            const int top = std::min(int(std::floor(level / vs)) - base, d.y);
            if (top <= 1) continue;
            const uint8_t w = water = columnWater(x, z, water);
            for (int y = 1; y < top; ++y) // row 0 is bedrock
                if (o.get({x, y, z}) == 0) {
                    o.set({x, y, z}, w);
                    o.mayHaveGlass = true;
                    if (o.glassTop >= 0) o.glassTop = std::max(o.glassTop, y + 1);
                }
        }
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
    const glm::vec2 extent = m_map->size() + 2.0f * m_settings.beyondMap;
    while (top < kMaxLodLevel && lodTileSize(top) * 3.0f < std::max(extent.x, extent.y)) ++top;
    const auto tSel = Clock::now();
    std::vector<uint64_t> want;
    {
        const float size = lodTileSize(top);
        const glm::ivec2 r0(glm::floor((m_map->minCorner() - m_settings.beyondMap) / size)),
            r1(glm::floor((m_map->maxCorner() + m_settings.beyondMap) / size));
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
    // Can go on screen this frame: shown, or generated and uploaded (empty tiles are never uploaded),
    // or waited long enough for the upload.
    auto drawable = [](const LodTile& t) {
        return !t.object || t.object->solidCount() == 0 || t.object->onGpu() || t.waitedFrames >= kMaxUploadWaitFrames;
    };
    auto isShowable = [&](uint64_t k) {
        if (m_lod.count(k)) return true;
        const auto it = m_lodReady.find(k);
        return it != m_lodReady.end() && drawable(it->second);
    };
    m_stats.lodSelectMs = std::chrono::duration<float, std::milli>(Clock::now() - tSel).count();
    const auto tLaunch0 = Clock::now();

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
        const bool ahead = m_settings.prepareInBackground;
        m_lodPending.emplace(k, std::async(std::launch::async, [this, level, c, ahead, damage = damageFor(k)] {
            VoxelObject o = m_generator.generateLod(level, c, damage);
            if (ahead && o.solidCount() > 0) VoxelRenderer::prepare(o); // occupancy bricks off the main thread
            return o;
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

    const auto tSwap = Clock::now();
    m_stats.lodLaunchMs = std::chrono::duration<float, std::milli>(tSwap - tLaunch0).count();
    // 3. Collect finished tiles.
    for (auto it = m_lodPending.begin(); it != m_lodPending.end();) {
        if (it->second.wait_for(0s) != std::future_status::ready) { ++it; continue; }
        const uint64_t k = it->first;
        auto object = std::make_unique<VoxelObject>(it->second.get());
        it = m_lodPending.erase(it);
        if (!wanted.count(k)) { discardLater(std::move(object)); continue; }
        LodTile tile{lodCoord(k), lodLevel(k), std::move(object)};
        // Edited: the shown tile stays until the new one is uploaded (step 4).
        auto& slot = m_lod.count(k) ? m_lodReplace[k] : m_lodReady[k];
        discardLater(std::move(slot.object)); // an older result still waiting
        slot = std::move(tile);
    }
    std::erase_if(m_lodReady, [&](auto& kv) {
        if (wanted.count(kv.first)) return false;
        discardLater(std::move(kv.second.object));
        return true;
    });

    // 4. Swap tiles. A shown tile that's no longer wanted stays while any wanted tile over it is
    //    still generating or not uploaded yet; a ready tile waits while it's under such a tile, or
    //    until it's uploaded itself. So the ground never has holes or doubled tiles while the detail
    //    changes. Regenerated shown tiles are swapped in place once uploaded. (Uploads wait at most
    //    kMaxUploadWaitFrames.)
    for (auto* tiles : {&m_lodReady, &m_lodReplace})
        for (auto& [k, t] : *tiles) ++t.waitedFrames;
    for (auto it = m_lodReplace.begin(); it != m_lodReplace.end();) {
        auto shown = m_lod.find(it->first);
        if (shown == m_lod.end()) { // the shown tile went away meanwhile
            discardLater(std::move(it->second.object));
            it = m_lodReplace.erase(it);
        } else if (drawable(it->second)) {
            discardLater(std::move(shown->second.object));
            shown->second = std::move(it->second);
            it = m_lodReplace.erase(it);
        } else {
            ++it;
        }
    }
    // Wanted tiles that can't show yet: usually a few dozen of the thousands wanted, so the overlap
    // tests below stay cheap even while many old tiles are kept.
    std::vector<uint64_t> notShowable;
    for (uint64_t w : want)
        if (!isShowable(w)) notShowable.push_back(w);
    std::vector<uint64_t> kept;
    for (auto it = m_lod.begin(); it != m_lod.end();) {
        const uint64_t k = it->first;
        if (wanted.count(k)) { ++it; continue; }
        bool waiting = false;
        for (uint64_t w : notShowable)
            if (overlaps(k, w)) { waiting = true; break; }
        if (waiting) {
            kept.push_back(k);
            ++it;
        } else {
            discardLater(std::move(it->second.object));
            it = m_lod.erase(it);
        }
    }
    for (auto it = m_lodReady.begin(); it != m_lodReady.end();) {
        bool blocked = !drawable(it->second);
        for (uint64_t k : kept)
            if (overlaps(k, it->first)) { blocked = true; break; }
        if (blocked) { ++it; continue; }
        m_lod.emplace(it->first, std::move(it->second));
        it = m_lodReady.erase(it);
    }

    m_stats.lodKept = int(kept.size());
    const auto tSwapEnd = Clock::now();
    m_stats.lodSwapMs = std::chrono::duration<float, std::milli>(tSwapEnd - tSwap).count();
    // 5. Start the missing tiles, nearest first.
    std::vector<std::pair<float, uint64_t>> missing;
    for (uint64_t k : want)
        if (!isReady(k) && !m_lodPending.count(k)) missing.push_back({boxDist(k), k});
    std::sort(missing.begin(), missing.end());
    for (const auto& [d, k] : missing) {
        if (int(m_lodPending.size()) >= m_settings.maxLodGenerating) break;
        launch(k);
    }
    m_stats.lodLaunchMs += std::chrono::duration<float, std::milli>(Clock::now() - tSwapEnd).count();
    m_stats.lodGenerating = int(m_lodPending.size());
}

} // namespace voxel
