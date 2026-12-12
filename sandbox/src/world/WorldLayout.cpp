#include "world/WorldLayout.h"
#include "world/NaturalTerrain.h"
#include "voxel/world/Noise.h"
#include "voxel/world/TerrainMap.h"
#include <algorithm>
#include <cmath>
#include <future>
#include <glm/glm.hpp>
#include <queue>
#include <random>
#include <thread>

namespace game {

using voxel::TerrainMap;

struct WorldLayout::Noises {
    voxel::Noise2D coast, floor, basin, meander;
    explicit Noises(uint32_t seed) : coast(seed ^ 0xC0A57u), floor(seed ^ 0xF1002u), basin(seed ^ 0xBA51Au), meander(seed ^ 0x3EA9Du) {}
};

namespace {
float smoothstep(float a, float b, float x) {
    const float t = glm::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Runs f(row) for rows [0, n) on all cores.
template <class F> void parallelRows(int n, F&& f) {
    const int threads = std::max(1, int(std::thread::hardware_concurrency()));
    std::vector<std::future<void>> jobs;
    for (int t = 0; t < threads; ++t)
        jobs.push_back(std::async(std::launch::async, [&, t] {
            for (int r = t; r < n; r += threads) f(r);
        }));
    for (auto& j : jobs) j.get();
}

// Distance from p to segment ab, and where along it (0..1) the nearest point is.
float segmentDistance(glm::vec2 p, glm::vec2 a, glm::vec2 b, float& t) {
    const glm::vec2 ab = b - a;
    const float len2 = glm::dot(ab, ab);
    t = len2 > 1e-6f ? glm::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
    return glm::length(p - (a + ab * t));
}

constexpr float kBankReach = 12.0f;   // past a river's edge: its water layer and the levee that holds it
constexpr float kBankSlope = 0.35f;   // banks rise this much per meter beyond the levee
} // namespace

WorldLayout::WorldLayout(const TerrainNoiseParams& params, glm::vec2 mapMin, glm::vec2 mapMax,
                         std::function<float(glm::vec2)> land)
    : m_p(params), m_min(mapMin), m_max(mapMax), m_land(std::move(land)), m_noise(std::make_shared<Noises>(params.seed)) {
    const glm::vec2 size = mapMax - mapMin;
    const float side = std::min(size.x, size.y);
    m_oceanWidth = std::min(params.oceanWidth, side * 0.12f);

    // --- Lake basins: spread out, away from the sea and the start area ------------------------
    std::mt19937 rng(params.seed * 2654435761u + 17u);
    const float lakeR = std::min(params.lakeRadius, side * 0.04f);
    const float margin = m_oceanWidth + params.coastNoise + lakeR * 1.5f;
    if (side > 4000.0f)
        for (int tries = 0; tries < 400 && int(m_basins.size()) < int(params.lakeCount); ++tries) {
            std::uniform_real_distribution<float> ux(mapMin.x + margin, mapMax.x - margin), uz(mapMin.y + margin, mapMax.y - margin);
            const glm::vec2 c(ux(rng), uz(rng));
            if (glm::length(c) < 1800.0f) continue; // keep the airfield's surroundings dry
            bool apart = true;
            for (const Lake& l : m_basins) apart = apart && glm::distance(l.center, c) > side * 0.16f;
            if (!apart) continue;
            std::uniform_real_distribution<float> ur(0.6f, 1.3f);
            m_basins.push_back({c, lakeR * ur(rng)});
        }

    // --- Coarse grid: heights, then a priority flood from the sea -----------------------------
    m_n = glm::ivec2(glm::ceil(size / m_cell)) + 1;
    const size_t N = size_t(m_n.x) * size_t(m_n.y);
    std::vector<float> hc(N);
    auto center = [&](size_t i) { return m_min + glm::vec2(float(i % size_t(m_n.x)), float(i / size_t(m_n.x))) * m_cell; };
    parallelRows(m_n.y, [&](int k) {
        for (int i = 0; i < m_n.x; ++i) {
            const size_t c = size_t(k) * size_t(m_n.x) + size_t(i);
            hc[c] = shape(center(c));
        }
    });

    std::vector<float> filled(N, 0.0f);
    std::vector<int32_t> down(N, -1);
    std::vector<uint8_t> state(N, 0); // 1 queued, 2 sea (a seed)
    std::vector<uint32_t> order;      // cells in the order they were reached: downstream first
    order.reserve(N);
    using Item = std::pair<float, uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    for (size_t c = 0; c < N; ++c) {
        const int i = int(c % size_t(m_n.x)), k = int(c / size_t(m_n.x));
        const bool border = i == 0 || k == 0 || i == m_n.x - 1 || k == m_n.y - 1;
        const bool sea = m_oceanWidth > 0.0f && hc[c] < params.seaLevel && edgeDistance(center(c)) < m_oceanWidth + params.coastNoise;
        if (!border && !sea) continue;
        filled[c] = hc[c];
        state[c] = sea || hc[c] < params.seaLevel ? 2 : 1;
        open.push({filled[c], uint32_t(c)});
    }
    static const int kDx[8] = {1, -1, 0, 0, 1, 1, -1, -1}, kDz[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    while (!open.empty()) {
        const auto [f, c] = open.top();
        open.pop();
        order.push_back(c);
        const int i = int(c % uint32_t(m_n.x)), k = int(c / uint32_t(m_n.x));
        for (int d = 0; d < 8; ++d) {
            const int ni = i + kDx[d], nk = k + kDz[d];
            if (ni < 0 || nk < 0 || ni >= m_n.x || nk >= m_n.y) continue;
            const size_t nc = size_t(nk) * size_t(m_n.x) + size_t(ni);
            if (state[nc]) continue;
            state[nc] = 1;
            filled[nc] = std::max(hc[nc], f + (d < 4 ? 0.01f : 0.014f)); // a tiny slope across flats
            down[nc] = int32_t(c);
            open.push({filled[nc], uint32_t(nc)});
        }
    }

    // --- Lakes: closed basins the flood filled, flat at their lowest filled level ------------
    m_lakeLevel.assign(N, TerrainMap::kNoWater);
    {
        std::vector<int32_t> comp(N, -1);
        std::vector<uint32_t> stack, cells;
        for (size_t c0 = 0; c0 < N; ++c0) {
            if (comp[c0] >= 0 || state[c0] == 2 || filled[c0] - hc[c0] < 0.6f) continue;
            cells.clear();
            stack.push_back(uint32_t(c0));
            comp[c0] = int32_t(c0);
            float level = filled[c0];
            while (!stack.empty()) {
                const uint32_t c = stack.back();
                stack.pop_back();
                cells.push_back(c);
                level = std::min(level, filled[c]);
                const int i = int(c % uint32_t(m_n.x)), k = int(c / uint32_t(m_n.x));
                for (int d = 0; d < 8; ++d) {
                    const int ni = i + kDx[d], nk = k + kDz[d];
                    if (ni < 0 || nk < 0 || ni >= m_n.x || nk >= m_n.y) continue;
                    const size_t nc = size_t(nk) * size_t(m_n.x) + size_t(ni);
                    if (comp[nc] >= 0 || state[nc] == 2 || filled[nc] - hc[nc] < 0.6f) continue;
                    comp[nc] = int32_t(c0);
                    stack.push_back(uint32_t(nc));
                }
            }
            // Only the dug basins hold lakes; the many small hollows of the noise land stay dry (rivers
            // cut through them instead). A basin that spills into a huge low area is dropped too.
            bool basin = false;
            for (uint32_t c : cells)
                for (const Lake& l : m_basins) basin = basin || glm::distance(center(c), l.center) < l.radius * 0.5f;
            if (!basin || cells.size() < 8 || cells.size() > 6000) continue;
            ++m_lakeCount;
            for (uint32_t c : cells) m_lakeLevel[c] = level;
        }
        // A ring of shore cells around each lake gets its level too (they're higher, so dry, but the
        // water layer then reaches every shore point). Not cells lower than the lake: its outlet.
        std::vector<float> ring = m_lakeLevel;
        for (size_t c = 0; c < N; ++c) {
            if (m_lakeLevel[c] > TerrainMap::kNoWater) continue;
            const int i = int(c % size_t(m_n.x)), k = int(c / size_t(m_n.x));
            for (int d = 0; d < 8; ++d) {
                const int ni = i + kDx[d], nk = k + kDz[d];
                if (ni < 0 || nk < 0 || ni >= m_n.x || nk >= m_n.y) continue;
                const float l = m_lakeLevel[size_t(nk) * size_t(m_n.x) + size_t(ni)];
                if (l > TerrainMap::kNoWater && hc[c] > l - 0.5f) ring[c] = std::max(ring[c], l);
            }
        }
        m_lakeLevel.swap(ring);
        m_lakeRing.assign(N, 0);
        for (size_t c = 0; c < N; ++c) m_lakeRing[c] = m_lakeLevel[c] > TerrainMap::kNoWater && ring[c] <= TerrainMap::kNoWater;
    }

    // --- Rivers: cells draining more than riverArea, traced from their sources to the sea ------
    if (params.riverArea > 0.0f) {
        std::vector<float> area(N, m_cell * m_cell);
        for (size_t n = order.size(); n-- > 0;) {
            const uint32_t c = order[n];
            if (down[c] >= 0) area[size_t(down[c])] += area[c];
        }
        const float minArea = params.riverArea * 1e6f;
        auto isRiver = [&](size_t c) { return state[c] != 2 && area[c] >= minArea; };
        std::vector<uint8_t> hasUp(N, 0), visited(N, 0);
        for (size_t c = 0; c < N; ++c)
            if (isRiver(c) && down[c] >= 0 && isRiver(size_t(down[c]))) hasUp[size_t(down[c])] = 1;
        auto jitter = [&](size_t c) {
            const glm::vec2 p = center(c);
            // Small jitter per cell, plus broad bends: flow over flat ground runs in straight grid lines.
            const glm::vec2 small(m_noise->meander.perlin(p / 90.0f), m_noise->meander.perlin(p / 90.0f + 31.7f));
            const glm::vec2 broad(m_noise->meander.fbm(p / 520.0f + 7.1f, 2), m_noise->meander.fbm(p / 520.0f + 63.3f, 2));
            return p + small * (m_cell * 0.45f) + broad * 2.5f * 90.0f;
        };
        auto pointAt = [&](size_t c) {
            Point pt;
            pt.p = jitter(c);
            pt.lake = m_lakeLevel[c] > TerrainMap::kNoWater && !m_lakeRing[c];
            // A meter under the ground at the cell center; the running minimum below makes rivers cut
            // through the rims of hollows rather than fill them.
            pt.level = pt.lake ? m_lakeLevel[c] : std::max(hc[c] - 1.0f, params.seaLevel);
            if (state[c] == 2) pt.level = params.seaLevel;
            pt.width = std::min(params.riverWidth * std::sqrt(area[c] / minArea), 140.0f);
            return pt;
        };
        for (size_t s = 0; s < N; ++s) {
            if (!isRiver(s) || hasUp[s]) continue;
            std::vector<Point> chain;
            size_t c = s;
            while (true) {
                chain.push_back(pointAt(c));
                if (visited[c] || state[c] == 2 || down[c] < 0) break; // joined another river, or the sea
                visited[c] = 1;
                c = size_t(down[c]);
            }
            if (chain.size() < 3) continue;
            ++m_riverCount;
            // Water only runs downhill.
            for (size_t n = 1; n < chain.size(); ++n) chain[n].level = std::min(chain[n].level, chain[n - 1].level);
            // Two rounds of corner cutting (Chaikin) for smooth bends; the ends stay put so rivers meet.
            for (int round = 0; round < 3; ++round) {
                std::vector<Point> sm{chain.front()};
                for (size_t n = 0; n + 1 < chain.size(); ++n) {
                    const Point &a = chain[n], &b = chain[n + 1];
                    auto mix = [&](float t) {
                        return Point{glm::mix(a.p, b.p, t), glm::mix(a.level, b.level, t), glm::mix(a.width, b.width, t), t < 0.5f ? a.lake : b.lake};
                    };
                    sm.push_back(mix(0.25f));
                    sm.push_back(mix(0.75f));
                }
                sm.push_back(chain.back());
                chain.swap(sm);
            }
            for (size_t n = 0; n + 1 < chain.size(); ++n)
                if (!(chain[n].lake && chain[n + 1].lake)) m_segments.push_back({chain[n], chain[n + 1]});
        }
    }
    m_buckets = glm::ivec2(glm::ceil(size / m_bucket)) + 1;
    m_bucketSegs.assign(size_t(m_buckets.x) * size_t(m_buckets.y), {});
    for (uint32_t si = 0; si < uint32_t(m_segments.size()); ++si) {
        const Segment& sg = m_segments[si];
        // A bank reaches as far as it takes to climb out of the deepest likely valley.
        const float reach = std::max(sg.a.width, sg.b.width) * 0.5f + kBankReach + 40.0f / kBankSlope;
        const glm::ivec2 b0 = glm::clamp(glm::ivec2(glm::floor((glm::min(sg.a.p, sg.b.p) - reach - m_min) / m_bucket)), glm::ivec2(0), m_buckets - 1);
        const glm::ivec2 b1 = glm::clamp(glm::ivec2(glm::floor((glm::max(sg.a.p, sg.b.p) + reach - m_min) / m_bucket)), glm::ivec2(0), m_buckets - 1);
        for (int z = b0.y; z <= b1.y; ++z)
            for (int x = b0.x; x <= b1.x; ++x) m_bucketSegs[size_t(z) * size_t(m_buckets.x) + size_t(x)].push_back(si);
    }
}

float WorldLayout::edgeDistance(glm::vec2 p) const {
    return plainEdgeDistance(p) + m_noise->coast.fbm(p / 2600.0f, 4) * 2.5f * m_p.coastNoise;
}

float WorldLayout::plainEdgeDistance(glm::vec2 p) const {
    const glm::vec2 d = glm::min(p - m_min, m_max - p);
    return std::min(d.x, d.y);
}

float WorldLayout::shape(glm::vec2 p) const {
    float h = m_land(p);
    for (const Lake& l : m_basins) {
        const float dist = glm::length(p - l.center);
        // fbm stays within -1..1, so a basin never reaches past 1.6 * 1.875 radii: skip its noise there.
        if (dist >= l.radius * 1.6f * (1.0f + 0.35f * 2.5f)) continue;
        const float r = l.radius * (1.0f + 0.35f * m_noise->basin.fbm(p / 260.0f, 3) * 2.5f);
        const float x = dist / r;
        if (x < 1.6f) h -= m_p.lakeDepth * (1.0f - smoothstep(0.0f, 1.6f, x));
    }
    // Far enough inland that even the most wandering coastline leaves the land as it is (the same
    // fbm bound as above): skip the coast noise.
    if (m_oceanWidth > 0.0f && plainEdgeDistance(p) - 2.5f * m_p.coastNoise < m_oceanWidth + 700.0f) {
        const float e = edgeDistance(p);
        const float t = smoothstep(m_oceanWidth - 500.0f, m_oceanWidth + 700.0f, e);
        if (t < 1.0f) {
            const float out = m_oceanWidth - e; // > 0: out at sea
            const float floorH = m_p.seaLevel - 3.0f - m_p.seaDepth * smoothstep(0.0f, 1400.0f, out) * (0.8f + 0.2f * m_noise->floor.fbm(p / 700.0f, 3) * 2.5f);
            h = glm::mix(floorH, h, t);
        }
    }
    return h;
}

int WorldLayout::cellIndex(glm::vec2 p) const {
    const glm::ivec2 c = glm::clamp(glm::ivec2(glm::round((p - m_min) / m_cell)), glm::ivec2(0), m_n - 1);
    return c.y * m_n.x + c.x;
}

template <class F> void WorldLayout::forSegments(glm::vec2 p, F&& f) const {
    if (m_segments.empty()) return;
    const glm::ivec2 b = glm::clamp(glm::ivec2(glm::floor((p - m_min) / m_bucket)), glm::ivec2(0), m_buckets - 1);
    for (uint32_t si : m_bucketSegs[size_t(b.y) * size_t(m_buckets.x) + size_t(b.x)]) {
        const Segment& s = m_segments[si];
        float t;
        const float d = segmentDistance(p, s.a.p, s.b.p, t);
        f(d, glm::mix(s.a.level, s.b.level, t), glm::mix(s.a.width, s.b.width, t) * 0.5f);
    }
}

float WorldLayout::height(glm::vec2 p) const {
    float h = shape(p);
    const int c = cellIndex(p);
    // Shore cells of a lake rise just above its surface, so the lake's water ends at a shore.
    if (m_lakeRing[size_t(c)]) h = std::max(h, m_lakeLevel[size_t(c)] + 0.3f);
    // River channels: a rounded bed under the surface, a levee just above it, then banks that climb
    // at kBankSlope until they meet the land. Lowest wins where rivers meet.
    float carve = 1e9f, levee = -1e9f;
    bool inChannel = false;
    forSegments(p, [&](float d, float level, float hw) {
        const float depth = 1.2f + hw * 0.08f;
        if (d < hw) {
            const float u = d / hw;
            carve = std::min(carve, level - 0.4f - depth * (1.0f - u * u));
            inChannel = true;
        } else {
            carve = std::min(carve, level + 0.3f + std::max(d - hw - kBankReach, 0.0f) * kBankSlope);
            if (d < hw + kBankReach) levee = std::max(levee, level + 0.3f);
        }
    });
    h = std::min(h, carve);
    const bool inLake = m_lakeLevel[size_t(c)] > TerrainMap::kNoWater && !m_lakeRing[size_t(c)];
    if (!inChannel && !inLake) h = std::max(h, std::min(levee, carve));
    return h;
}

float WorldLayout::waterLevel(glm::vec2 p) const {
    float level = TerrainMap::kNoWater;
    if (m_oceanWidth > 0.0f && plainEdgeDistance(p) - 2.5f * m_p.coastNoise < m_oceanWidth + 1200.0f &&
        edgeDistance(p) < m_oceanWidth + 1200.0f)
        level = m_p.seaLevel;
    const float lake = m_lakeLevel[size_t(cellIndex(p))];
    level = std::max(level, lake);
    forSegments(p, [&](float d, float l, float hw) {
        if (d < hw + kBankReach) level = std::max(level, l);
    });
    return level;
}

} // namespace game
