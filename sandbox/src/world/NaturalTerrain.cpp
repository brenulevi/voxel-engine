#include "world/NaturalTerrain.h"
#include "world/WorldLayout.h"
#include "voxel/core/Log.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>
#include <system_error>
#include <cmath>
#include <cstring>
#include <limits>

namespace game {

using voxel::Material;
using voxel::Noise2D;
using voxel::TerrainColumn;
using voxel::TerrainMap;

namespace {
float smoothstep(float a, float b, float x) {
    float t = glm::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Field list shared by save and load, so they can't drift apart (same order as the old engine
// format, so existing .terrain files keep their settings).
template <class P, class F> void forEachNoiseFloat(P& p, F&& f) {
    for (auto* v : {&p.baseHeight, &p.warp, &p.continentalScale, &p.continentalHeight, &p.hillScale, &p.hillHeight,
                    &p.bumpScale, &p.bumpHeight, &p.mountainScale, &p.mountainHeight, &p.mountainStart,
                    &p.mountainFull, &p.flatRadius, &p.flatBlend, &p.detailScale, &p.detailHeight, &p.landLift,
                    &p.seaLevel, &p.oceanWidth, &p.coastNoise, &p.seaDepth, &p.lakeCount, &p.lakeRadius, &p.lakeDepth,
                    &p.riverArea, &p.riverWidth})
        f(*v);
}

std::vector<uint8_t> serialize(const TerrainNoiseParams& p) {
    std::vector<uint8_t> out(sizeof(uint32_t));
    std::memcpy(out.data(), &p.seed, sizeof(uint32_t));
    forEachNoiseFloat(p, [&](const float& v) {
        const size_t at = out.size();
        out.resize(at + sizeof(float));
        std::memcpy(out.data() + at, &v, sizeof(float));
    });
    return out;
}

TerrainNoiseParams deserialize(const std::vector<uint8_t>& in) {
    TerrainNoiseParams p;
    size_t at = 0;
    auto read = [&](void* dst, size_t n) {
        if (at + n > in.size()) return;
        std::memcpy(dst, in.data() + at, n);
        at += n;
    };
    read(&p.seed, sizeof(uint32_t));
    forEachNoiseFloat(p, [&](float& v) { read(&v, sizeof(float)); });
    return p;
}

float noiseHeight(const TerrainNoiseParams& s, const Noise2D& n, glm::vec2 p) {
    // Domain warp: bend the input a little so features don't line up with the noise lattice.
    const glm::vec2 warp(n.fbm(p / 300.0f, 3), n.fbm(p / 300.0f + glm::vec2(5.2f, 1.3f), 3));
    const glm::vec2 q = p + warp * s.warp;
    // fbm stays mostly within +-0.4, so each layer is scaled up to roughly +-1 first.
    const float continental = n.fbm(q / s.continentalScale, 4) * 2.5f;
    const float hills = n.fbm(q / s.hillScale, 5) * 2.5f * s.hillHeight;
    const float bumps = n.fbm(q / s.bumpScale, 3) * 2.5f * s.bumpHeight;
    const float mask = smoothstep(s.mountainStart, s.mountainFull, continental);
    const float ridge = n.ridged(q / s.mountainScale, 5);
    const float mountains = ridge * std::sqrt(ridge) * s.mountainHeight * mask;
    float h = s.baseHeight + s.landLift + continental * s.continentalHeight + hills + bumps + mountains;
    if (s.flatRadius > 0.0f) h *= smoothstep(s.flatRadius, s.flatRadius + s.flatBlend, glm::length(p));
    return h;
}
} // namespace

const char* terrainPaintName(TerrainPaint p) {
    static const char* kNames[] = {"Auto", "Grass", "Dirt", "Stone", "Sand", "Snow", "Runway", "Runway mark"};
    auto i = size_t(p);
    return i < size_t(TerrainPaint::Count) ? kNames[i] : "?";
}

// --- Look ----------------------------------------------------------------------------

NaturalTerrainStyle::NaturalTerrainStyle(const TerrainNoiseParams& params)
    : m_detailScale(params.detailScale), m_detailHeight(params.detailHeight), m_seaLevel(params.seaLevel), m_detail(params.seed ^ 0x9E3779B9u),
      m_variation(7919u) {}

voxel::Palette NaturalTerrainStyle::palette() const {
    voxel::Palette p;
    p.set(Grass,     {86, 128, 50, 255},   Material::Dirt);
    p.set(GrassDark, {76, 117, 45, 255},   Material::Dirt);
    p.set(Dirt,      {112, 84, 58, 255},   Material::Dirt);
    p.set(Stone,     {122, 120, 114, 255}, Material::Stone);
    p.set(Sand,      {196, 180, 130, 255}, Material::Dirt);
    p.set(Snow,      {236, 239, 243, 255}, Material::Dirt);
    p.set(Bedrock,   {42, 40, 38, 255},    Material::Bedrock);
    p.set(Asphalt,   {58, 60, 62, 255},    Material::Stone);
    p.set(Marking,   {226, 226, 220, 255}, Material::Stone);
    // Water's color is what it scatters back (deep water's own color); how clear it is comes from
    // the engine's water absorption.
    // Water's alpha is its wave strength (VoxelRenderSettings::Waves): the sea gets full waves.
    p.set(Water,     {34, 96, 112, 255},   Material::Water);
    p.set(CalmWater, {34, 96, 112, 50},    Material::Water);
    p.set(Mud,       {92, 82, 66, 255},    Material::Dirt);
    p.set(DeepFloor, {24, 44, 52, 255},    Material::Dirt);  // raised floor of deep water: reads as depth
    // Opaque water for far tiles, roughly the color see-through water shows at that depth.
    p.set(FarWaterShallow, {52, 142, 142, 255}, Material::WaterSurface);
    p.set(FarWaterMid,     {36, 112, 134, 255}, Material::WaterSurface);
    p.set(FarWaterDeep,    {30, 86, 120, 255},  Material::WaterSurface);
    return p;
}

float NaturalTerrainStyle::detail(float x, float z, uint8_t paint) const {
    if (m_detailHeight <= 0.0f || paint >= uint8_t(TerrainPaint::Runway)) return 0.0f;
    return m_detail.fbm(glm::vec2(x, z) / m_detailScale, 3) * 2.5f * m_detailHeight;
}

uint8_t NaturalTerrainStyle::water(const TerrainColumn& c) const {
    return c.water <= m_seaLevel + 0.5f ? Water : CalmWater;
}

uint8_t NaturalTerrainStyle::farWater(const TerrainColumn& c) const {
    const float depth = c.water - c.height + c.depthBelow;
    return depth < 1.5f ? FarWaterShallow : depth < 5.0f ? FarWaterMid : FarWaterDeep;
}

uint8_t NaturalTerrainStyle::surfaceKind(const TerrainColumn& c) const {
    if (c.depthBelow > 0.0f) return DeepFloor;
    const float x = c.x, z = c.z, h = c.height, slope = c.slope;
    switch (TerrainPaint(c.paint)) {
        case TerrainPaint::Grass: return m_variation.fbm({x / 7.0f, z / 7.0f}, 2) > 0.1f ? GrassDark : Grass;
        case TerrainPaint::Dirt: return Dirt;
        case TerrainPaint::Stone: return Stone;
        case TerrainPaint::Sand: return Sand;
        case TerrainPaint::Snow: return Snow;
        case TerrainPaint::Runway: return Asphalt;
        case TerrainPaint::RunwayMark: return Marking;
        default: break; // Auto
    }
    if (slope > 1.1f) return Stone;                 // cliffs
    if (c.water > h) return c.water - h < 1.5f ? Sand : Mud; // under water: sandy shallows, muddy bottom
    if (c.water > h - 1.2f) return Sand;            // beaches and river banks
    if (h > 45.0f + m_variation.perlin({x / 40.0f, z / 40.0f}) * 6.0f) return slope < 0.8f ? Snow : Stone;
    if (h > 34.0f && slope > 0.6f) return Stone;    // rocky high ground
    if (h < -3.0f) return Sand;                     // low basins
    return m_variation.fbm({x / 7.0f, z / 7.0f}, 2) > 0.1f ? GrassDark : Grass;
}

void NaturalTerrainStyle::fillColumn(const TerrainColumn& c, uint8_t* out, int depth) const {
    const uint8_t surf = surfaceKind(c);
    const uint8_t under = (surf == Sand) ? Sand : (surf == Stone || surf == Snow || surf == Asphalt || surf == Marking) ? Stone : Dirt;
    if (c.lodLevel == 0) {
        // Near tiles: the surface voxel, 4 voxels of what's under it (snow two deep), then stone.
        for (int d = 0; d < depth; ++d) {
            uint8_t v = d == 0 ? surf : d < 5 ? under : uint8_t(Stone);
            if (surf == Snow && d == 1) v = Snow;
            out[d] = v;
        }
    } else {
        // Far tiles: about half a meter of what's under the surface, at least one voxel.
        const int underRows = std::max(1, int(0.5f / c.voxelSize));
        for (int d = 0; d < depth; ++d) out[d] = d == 0 ? surf : d <= underRows ? under : uint8_t(Stone);
    }
}

// --- Generation ------------------------------------------------------------------------

void generateNaturalTerrain(TerrainMap& map, const TerrainNoiseParams& params, std::atomic<float>* progress) {
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a) { return int(std::chrono::duration<float, std::milli>(Clock::now() - a).count()); };
    const Noise2D n(params.seed);
    auto t = Clock::now();
    const WorldLayout world(params, map.minCorner(), map.maxCorner(), [&](glm::vec2 p) { return noiseHeight(params, n, p); });
    const int layoutMs = ms(t);
    t = Clock::now();
    map.generate([&](glm::vec2 p) { return world.height(p); }, progress);
    const int heightMs = ms(t);
    t = Clock::now();
    map.generateWater([&](glm::vec2 p) { return world.waterLevel(p); });
    voxel::log::info("terrain: world layout with ", world.riverCount(), " rivers, ", world.lakeCount(), " lakes (layout ",
                     layoutMs, " ms, heights ", heightMs, " ms, water ", ms(t), " ms)");
    map.setUserData(serialize(params));
    map.setStyle(std::make_shared<NaturalTerrainStyle>(params));
}

// --- Map cache ---------------------------------------------------------------------------

namespace {
// Bump when the generator changes in a way the check below could miss (it samples the map).
constexpr uint32_t kCacheVersion = 1;

std::string cacheFile(const std::string& dir, glm::vec2 size, float cell, const TerrainNoiseParams& params) {
    std::vector<uint8_t> key = serialize(params);
    const float extra[3] = {size.x, size.y, cell};
    key.insert(key.end(), reinterpret_cast<const uint8_t*>(extra), reinterpret_cast<const uint8_t*>(extra) + sizeof(extra));
    key.insert(key.end(), reinterpret_cast<const uint8_t*>(&kCacheVersion), reinterpret_cast<const uint8_t*>(&kCacheVersion) + 4);
    uint64_t h = 1469598103934665603ull; // FNV-1a
    for (uint8_t b : key) h = (h ^ b) * 1099511628211ull;
    char name[64];
    std::snprintf(name, sizeof(name), "natural_%.0fm_%016llx.terrain", size.x, (unsigned long long)h);
    return (std::filesystem::path(dir) / name).string();
}

// Whether a cached map is what this generator makes now: thousands of height and water samples
// against the generator (the world layout takes ~0.1 s to build; the full map takes seconds).
bool matchesGenerator(const TerrainMap& map, const TerrainNoiseParams& params) {
    const Noise2D n(params.seed);
    const WorldLayout world(params, map.minCorner(), map.maxCorner(), [&](glm::vec2 p) { return noiseHeight(params, n, p); });
    std::mt19937 rng(12345u);
    const glm::ivec2 s = map.samples();
    const glm::vec2 lo = map.minCorner();
    int bad = 0;
    for (int i = 0; i < 20000; ++i) { // heights at sample points (one height step of rounding allowed)
        const glm::vec2 p = lo + glm::vec2(float(rng() % uint32_t(s.x)), float(rng() % uint32_t(s.y))) * map.cellSize();
        if (std::abs(world.height(p) - map.baseHeight(p.x, p.y)) > 0.05f) ++bad;
    }
    const glm::ivec2 ws = map.waterSamples();
    for (int i = 0; i < 5000; ++i) { // water where the generator puts some
        const glm::vec2 p = lo + glm::vec2(float(rng() % uint32_t(ws.x)), float(rng() % uint32_t(ws.y))) * map.waterCellSize();
        const float want = world.waterLevel(p);
        if (want > TerrainMap::kNoWater * 0.5f && std::abs(want - map.waterLevel(p.x, p.y)) > 0.05f) ++bad;
    }
    // A handful of samples may round the other way (other compiler, other build); a changed
    // generator changes thousands.
    return bad <= 20;
}

// Keeps the newest few cached maps (each is ~100 MB for 20 km).
void pruneCache(const std::filesystem::path& dir, size_t keep) {
    std::error_code ec;
    std::vector<std::filesystem::directory_entry> files;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".terrain") files.push_back(e);
    if (files.size() <= keep) return;
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        std::error_code e1, e2;
        return a.last_write_time(e1) > b.last_write_time(e2);
    });
    for (size_t i = keep; i < files.size(); ++i) std::filesystem::remove(files[i].path(), ec);
}
} // namespace

std::optional<TerrainMap> loadOrGenerateNaturalTerrain(glm::vec2 size, float cell, const TerrainNoiseParams& params,
                                                       const std::string& cacheDir, std::atomic<float>* progress,
                                                       bool* fromCache) {
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a) { return int(std::chrono::duration<float, std::milli>(Clock::now() - a).count()); };
    if (fromCache) *fromCache = false;
    const std::string file = cacheDir.empty() ? std::string() : cacheFile(cacheDir, size, cell, params);
    std::error_code ec;
    if (!file.empty() && std::filesystem::exists(file, ec)) {
        const auto t = Clock::now();
        auto map = TerrainMap::load(file, progress);
        const glm::ivec2 samples = glm::clamp(glm::ivec2(glm::round(size / cell)) + 1, glm::ivec2(2), glm::ivec2(TerrainMap::kMaxSamples));
        if (map && map->cellSize() == cell && map->samples() == samples && matchesGenerator(*map, params)) {
            applyNaturalStyle(*map);
            std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ec); // recently used
            voxel::log::info("terrain: map from the cache in ", ms(t), " ms (", file, ")");
            if (fromCache) *fromCache = true;
            return map;
        }
        voxel::log::info("terrain: cached map ", file, " is out of date, generating it again");
    }
    TerrainMap map(size, cell);
    generateNaturalTerrain(map, params, progress);
    if (!file.empty()) {
        // Written to a temporary name first, so an interrupted save never leaves a damaged cache.
        const auto t = Clock::now();
        std::filesystem::create_directories(cacheDir, ec);
        const std::string tmp = file + ".tmp";
        if (map.save(tmp)) {
            std::filesystem::rename(tmp, file, ec);
            if (ec) std::filesystem::remove(tmp, ec);
            else pruneCache(cacheDir, 3);
            voxel::log::info("terrain: cached the map in ", ms(t), " ms");
        } else {
            std::filesystem::remove(tmp, ec);
        }
    }
    return map;
}

TerrainNoiseParams applyNaturalStyle(TerrainMap& map) {
    const TerrainNoiseParams p = deserialize(map.userData());
    map.setStyle(std::make_shared<NaturalTerrainStyle>(p));
    return p;
}

// --- Runways ---------------------------------------------------------------------------

void buildRunway(TerrainMap& map, const Runway& r, float shoulder) {
    // Runway space: u along the strip (0..|length|), v across it (centered).
    const glm::vec2 dir = r.alongX ? glm::vec2(r.length < 0 ? -1.0f : 1.0f, 0.0f) : glm::vec2(0.0f, r.length < 0 ? -1.0f : 1.0f);
    const float len = std::abs(r.length), hw = r.width * 0.5f;
    const glm::vec2 end = r.start + dir * len;
    const glm::vec2 side = glm::vec2(-dir.y, dir.x);
    const glm::vec2 bmin = glm::min(r.start, end) - glm::vec2(hw + shoulder), bmax = glm::max(r.start, end) + glm::vec2(hw + shoulder);
    map.editRegion(bmin, bmax, [&](glm::vec2 pos, float& height, uint8_t& paint) {
        const glm::vec2 p = pos - r.start;
        const float u = glm::dot(p, dir), v = glm::dot(p, side);
        // Distance outside the paved rectangle (plus 4 m of level grass around it).
        const float du = std::max({-u, u - len, 0.0f}), dv = std::max(std::abs(v) - hw, 0.0f);
        const float out = std::max(glm::length(glm::vec2(du, dv)) - 4.0f, 0.0f);
        if (out >= shoulder) return;
        const float w = 1.0f - smoothstep(0.0f, shoulder, out);
        height = glm::mix(height, r.height, w);
        if (du > 0.0f || dv > 0.0f) {
            if (paint >= uint8_t(TerrainPaint::Runway)) paint = uint8_t(TerrainPaint::Auto);
            return;
        }
        // Markings: edge lines, a dashed centerline, threshold bars at both ends.
        const float av = std::abs(v);
        const bool edge = av > hw - 1.5f && av <= hw - 0.5f;
        const bool center = av < 0.6f && std::fmod(u, 36.0f) < 18.0f && u > 40.0f && u < len - 40.0f;
        const float endU = std::min(u, len - u);
        const bool threshold = endU > 6.0f && endU < 30.0f && av < hw - 3.0f && std::fmod(av + 0.75f, 3.0f) < 1.5f;
        paint = uint8_t(edge || center || threshold ? TerrainPaint::RunwayMark : TerrainPaint::Runway);
    });
}

Runway findRunwaySite(const TerrainMap& map, glm::vec2 around, float length, float width, float minDistance) {
    Runway best;
    best.width = width;
    float bestScore = std::numeric_limits<float>::max();
    const glm::vec2 dirs[4] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (int d = 0; d < 4; ++d)
        for (float offset : {-150.0f, -50.0f, 50.0f, 150.0f}) {
            const glm::vec2 dir = dirs[d], side(-dir.y, dir.x);
            const glm::vec2 start = around + dir * minDistance + side * offset;
            if (!map.contains(start.x, start.y) || !map.contains(start.x + dir.x * length, start.y + dir.y * length)) continue;
            float sum = 0.0f, sum2 = 0.0f;
            int n = 0;
            bool wet = false;
            for (float u = 0.0f; u <= length; u += 8.0f)
                for (float v : {-width * 0.5f, 0.0f, width * 0.5f}) {
                    const glm::vec2 p = start + dir * u + side * v;
                    const float h = map.baseHeight(p.x, p.y);
                    wet = wet || map.waterLevel(p.x, p.y) > h - 1.0f;
                    sum += h;
                    sum2 += h * h;
                    ++n;
                }
            if (wet) continue;
            const float mean = sum / float(n), var = std::max(sum2 / float(n) - mean * mean, 0.0f);
            const float score = var + std::abs(mean) * 0.5f; // prefer flat, and low (it's near the start area)
            if (score < bestScore) {
                bestScore = score;
                best.start = start;
                best.length = (d == 1 || d == 3) ? -length : length;
                best.alongX = d < 2;
                best.height = mean;
            }
        }
    return best;
}

} // namespace game
