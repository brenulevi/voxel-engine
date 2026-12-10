#include "voxel/world/TerrainMap.h"
#include "voxel/core/Log.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <future>
#include <mutex>
#include <thread>

namespace voxel {

const char* terrainPaintName(TerrainPaint p) {
    static const char* kNames[] = {"Auto", "Grass", "Dirt", "Stone", "Sand", "Snow", "Runway", "Runway mark"};
    auto i = size_t(p);
    return i < size_t(TerrainPaint::Count) ? kNames[i] : "?";
}

namespace {
float smoothstep(float a, float b, float x) {
    float t = glm::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

TerrainMap::TerrainMap(glm::vec2 sizeMeters, float cellSize)
    : m_samples(glm::clamp(glm::ivec2(glm::round(sizeMeters / cellSize)) + 1, glm::ivec2(2), glm::ivec2(kMaxSamples))),
      m_cell(cellSize),
      m_heights(size_t(m_samples.x) * size_t(m_samples.y), encode(0.0f)),
      m_paint(m_heights.size(), uint8_t(TerrainPaint::Auto)),
      m_detail(m_noise.seed ^ 0x9E3779B9u) {
    markDirty(minCorner(), maxCorner());
}

TerrainMap::TerrainMap(TerrainMap&& o) noexcept
    : m_samples(o.m_samples), m_cell(o.m_cell), m_heights(std::move(o.m_heights)), m_paint(std::move(o.m_paint)),
      m_noise(o.m_noise), m_detail(o.m_detail), m_dirty(std::move(o.m_dirty)), m_revision(o.m_revision) {}

TerrainMap& TerrainMap::operator=(TerrainMap&& o) noexcept {
    if (this != &o) {
        std::unique_lock lock(m_mutex);
        m_samples = o.m_samples;
        m_cell = o.m_cell;
        m_heights = std::move(o.m_heights);
        m_paint = std::move(o.m_paint);
        m_noise = o.m_noise;
        m_detail = o.m_detail;
        m_dirty = std::move(o.m_dirty);
        m_revision = o.m_revision + 1;
        m_dirty.push_back({minCorner(), maxCorner()});
    }
    return *this;
}

size_t TerrainMap::memoryFor(glm::vec2 sizeMeters, float cellSize) {
    const glm::ivec2 n = glm::clamp(glm::ivec2(glm::round(sizeMeters / cellSize)) + 1, glm::ivec2(2), glm::ivec2(kMaxSamples));
    return size_t(n.x) * size_t(n.y) * (sizeof(uint16_t) + 1);
}

uint16_t TerrainMap::encodeDithered(float h, uint32_t hash) {
    hash ^= hash >> 16; hash *= 0x7feb352du; hash ^= hash >> 15; hash *= 0x846ca68bu; hash ^= hash >> 16;
    const float r = float(hash >> 8) * (1.0f / 16777216.0f);
    return uint16_t(glm::clamp(std::floor(h / kHeightStep + r) + 32768.0f, 0.0f, 65535.0f));
}

bool TerrainMap::contains(float x, float z) const {
    const glm::vec2 lo = minCorner(), hi = maxCorner();
    return x >= lo.x && z >= lo.y && x <= hi.x && z <= hi.y;
}

float TerrainMap::baseHeight(float x, float z) const {
    const glm::vec2 g = (glm::vec2(x, z) - minCorner()) / m_cell;
    const glm::vec2 c = glm::clamp(g, glm::vec2(0.0f), glm::vec2(m_samples - 1));
    // Clamp the cell index itself: on big maps (8192 samples) "size - 1e-4" rounds back to size.
    const int i = std::min(int(c.x), m_samples.x - 2), k = std::min(int(c.y), m_samples.y - 2);
    const float fx = c.x - float(i), fz = c.y - float(k);
    const float a = sample(i, k), b = sample(i + 1, k), d = sample(i, k + 1), e = sample(i + 1, k + 1);
    return glm::mix(glm::mix(a, b, fx), glm::mix(d, e, fx), fz);
}

float TerrainMap::height(float x, float z) const {
    float h = baseHeight(x, z);
    if (m_noise.detailHeight > 0.0f && paint(x, z) < TerrainPaint::Runway) h += m_detail.fbm(glm::vec2(x, z) / m_noise.detailScale, 3) * 2.5f * m_noise.detailHeight;
    return h;
}

TerrainPaint TerrainMap::paint(float x, float z) const {
    const glm::vec2 g = glm::round((glm::vec2(x, z) - minCorner()) / m_cell);
    const glm::ivec2 c = glm::clamp(glm::ivec2(g), glm::ivec2(0), m_samples - 1);
    return TerrainPaint(m_paint[size_t(c.y) * size_t(m_samples.x) + size_t(c.x)]);
}

std::optional<glm::vec3> TerrainMap::raycast(glm::vec3 origin, glm::vec3 dir, float maxDistance) const {
    dir = glm::normalize(dir);
    const float step = m_cell * 0.5f;
    float prevT = 0.0f;
    float prevAbove = origin.y - height(origin.x, origin.z);
    for (float t = step; t <= maxDistance; t += step) {
        const glm::vec3 p = origin + dir * t;
        const float above = p.y - height(p.x, p.z);
        if (above <= 0.0f && contains(p.x, p.z)) {
            // Refine between the last two samples.
            float a = prevT, b = t;
            for (int i = 0; i < 8; ++i) {
                float m = 0.5f * (a + b);
                glm::vec3 q = origin + dir * m;
                (q.y - height(q.x, q.z) > 0.0f ? a : b) = m;
            }
            return origin + dir * b;
        }
        prevT = t;
        prevAbove = above;
    }
    (void)prevAbove;
    return std::nullopt;
}

float TerrainMap::noiseHeight(const Noise2D& n, glm::vec2 p) const {
    const TerrainNoiseParams& s = m_noise;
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
    float h = s.baseHeight + continental * s.continentalHeight + hills + bumps + mountains;
    if (s.flatRadius > 0.0f) h *= smoothstep(s.flatRadius, s.flatRadius + s.flatBlend, glm::length(p));
    return h;
}

void TerrainMap::generate(const TerrainNoiseParams& params, std::atomic<float>* progress) {
    std::unique_lock lock(m_mutex);
    std::atomic<int> rowsDone{0};
    m_noise = params;
    m_detail = Noise2D(params.seed ^ 0x9E3779B9u);
    const Noise2D n(params.seed);
    const glm::vec2 lo = minCorner();
    // Rows are independent: split them across threads.
    const int threads = std::max(1, int(std::thread::hardware_concurrency()));
    std::vector<std::future<void>> jobs;
    for (int t = 0; t < threads; ++t)
        jobs.push_back(std::async(std::launch::async, [&, t] {
            for (int k = t; k < m_samples.y; k += threads) {
                for (int i = 0; i < m_samples.x; ++i)
                    m_heights[size_t(k) * size_t(m_samples.x) + size_t(i)] =
                        encode(noiseHeight(n, lo + glm::vec2(float(i), float(k)) * m_cell));
                const int done = ++rowsDone;
                if (progress) progress->store(float(done) / float(m_samples.y), std::memory_order_relaxed);
            }
        }));
    for (auto& j : jobs) j.get();
    std::fill(m_paint.begin(), m_paint.end(), uint8_t(TerrainPaint::Auto));
    lock.unlock();
    markDirty(minCorner(), maxCorner());
}

void TerrainMap::applyBrush(const BrushStroke& b, float dt) {
    if (b.radius <= 0.0f) return;
    const glm::vec2 lo = minCorner();
    const glm::ivec2 i0 = glm::clamp(glm::ivec2(glm::floor((b.center - b.radius - lo) / m_cell)), glm::ivec2(0), m_samples - 1);
    const glm::ivec2 i1 = glm::clamp(glm::ivec2(glm::ceil((b.center + b.radius - lo) / m_cell)), glm::ivec2(0), m_samples - 1);
    if (i0.x >= i1.x && i0.y >= i1.y) return;

    std::unique_lock lock(m_mutex);
    // Smooth reads the old values (with a 2-sample border) while writing new ones.
    const glm::ivec2 s0 = glm::max(i0 - 2, glm::ivec2(0)), s1 = glm::min(i1 + 2, m_samples - 1);
    const int sw = s1.x - s0.x + 1;
    std::vector<float> src;
    if (b.brush == Brush::Smooth) {
        src.resize(size_t(sw) * size_t(s1.y - s0.y + 1));
        for (int k = s0.y; k <= s1.y; ++k)
            for (int i = s0.x; i <= s1.x; ++i) src[size_t(k - s0.y) * sw + size_t(i - s0.x)] = sample(i, k);
    }
    const uint32_t frameHash = uint32_t(m_revision * 0x9E3779B1ull);
    for (int k = i0.y; k <= i1.y; ++k)
        for (int i = i0.x; i <= i1.x; ++i) {
            const glm::vec2 p = lo + glm::vec2(float(i), float(k)) * m_cell;
            const float d = glm::length(p - b.center) / b.radius;
            if (d >= 1.0f) continue;
            const float w = (1.0f - d * d) * (1.0f - d * d); // smooth falloff to the edge
            const size_t idx = size_t(k) * size_t(m_samples.x) + size_t(i);
            float h = decode(m_heights[idx]);
            switch (b.brush) {
                case Brush::Raise: h += b.strength * w * dt; break;
                case Brush::Lower: h -= b.strength * w * dt; break;
                case Brush::Flatten: h = glm::mix(h, b.targetHeight, glm::clamp(b.strength * w * dt * 10.0f, 0.0f, 1.0f)); break;
                case Brush::Smooth: {
                    float sum = 0.0f;
                    int count = 0;
                    for (int dz = -2; dz <= 2; ++dz)
                        for (int dx = -2; dx <= 2; ++dx) {
                            int x = glm::clamp(i + dx, s0.x, s1.x), z = glm::clamp(k + dz, s0.y, s1.y);
                            sum += src[size_t(z - s0.y) * sw + size_t(x - s0.x)];
                            ++count;
                        }
                    h = glm::mix(h, sum / float(count), glm::clamp(b.strength * w * dt * 10.0f, 0.0f, 1.0f));
                    break;
                }
                case Brush::Paint:
                    if (w > 0.15f) m_paint[idx] = uint8_t(b.paint);
                    break;
            }
            if (b.brush != Brush::Paint) m_heights[idx] = encodeDithered(h, uint32_t(idx) * 0x85EBCA6Bu ^ frameHash);
        }
    lock.unlock();
    markDirty(b.center - b.radius, b.center + b.radius);
}

void TerrainMap::buildRunway(const Runway& r, float shoulder) {
    // Runway space: u along the strip (0..|length|), v across it (centered).
    const glm::vec2 dir = r.alongX ? glm::vec2(r.length < 0 ? -1.0f : 1.0f, 0.0f) : glm::vec2(0.0f, r.length < 0 ? -1.0f : 1.0f);
    const float len = std::abs(r.length), hw = r.width * 0.5f;
    const glm::vec2 end = r.start + dir * len;
    const glm::vec2 side = glm::vec2(-dir.y, dir.x);
    const glm::vec2 bmin = glm::min(r.start, end) - glm::vec2(hw + shoulder), bmax = glm::max(r.start, end) + glm::vec2(hw + shoulder);
    const glm::vec2 lo = minCorner();
    const glm::ivec2 i0 = glm::clamp(glm::ivec2(glm::floor((bmin - lo) / m_cell)), glm::ivec2(0), m_samples - 1);
    const glm::ivec2 i1 = glm::clamp(glm::ivec2(glm::ceil((bmax - lo) / m_cell)), glm::ivec2(0), m_samples - 1);
    std::unique_lock lock(m_mutex);
    for (int k = i0.y; k <= i1.y; ++k)
        for (int i = i0.x; i <= i1.x; ++i) {
            const glm::vec2 p = lo + glm::vec2(float(i), float(k)) * m_cell - r.start;
            const float u = glm::dot(p, dir), v = glm::dot(p, side);
            // Distance outside the paved rectangle (plus 4 m of level grass around it).
            const float du = std::max({-u, u - len, 0.0f}), dv = std::max(std::abs(v) - hw, 0.0f);
            const float out = std::max(glm::length(glm::vec2(du, dv)) - 4.0f, 0.0f);
            if (out >= shoulder) continue;
            const size_t idx = size_t(k) * size_t(m_samples.x) + size_t(i);
            const float w = 1.0f - smoothstep(0.0f, shoulder, out);
            m_heights[idx] = encode(glm::mix(decode(m_heights[idx]), r.height, w));
            if (du > 0.0f || dv > 0.0f) {
                if (m_paint[idx] >= uint8_t(TerrainPaint::Runway)) m_paint[idx] = uint8_t(TerrainPaint::Auto);
                continue;
            }
            // Markings: edge lines, a dashed centerline, threshold bars at both ends.
            const float av = std::abs(v);
            const bool edge = av > hw - 1.5f && av <= hw - 0.5f;
            const bool center = av < 0.6f && std::fmod(u, 36.0f) < 18.0f && u > 40.0f && u < len - 40.0f;
            const float endU = std::min(u, len - u);
            const bool threshold = endU > 6.0f && endU < 30.0f && av < hw - 3.0f && std::fmod(av + 0.75f, 3.0f) < 1.5f;
            m_paint[idx] = uint8_t(edge || center || threshold ? TerrainPaint::RunwayMark : TerrainPaint::Runway);
        }
    lock.unlock();
    markDirty(bmin, bmax);
}

TerrainMap::Runway TerrainMap::findRunwaySite(glm::vec2 around, float length, float width, float minDistance) const {
    Runway best;
    best.width = width;
    float bestScore = std::numeric_limits<float>::max();
    const glm::vec2 dirs[4] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (int d = 0; d < 4; ++d)
        for (float offset : {-150.0f, -50.0f, 50.0f, 150.0f}) {
            const glm::vec2 dir = dirs[d], side(-dir.y, dir.x);
            const glm::vec2 start = around + dir * minDistance + side * offset;
            if (!contains(start.x, start.y) || !contains(start.x + dir.x * length, start.y + dir.y * length)) continue;
            float sum = 0.0f, sum2 = 0.0f;
            int n = 0;
            for (float u = 0.0f; u <= length; u += 8.0f)
                for (float v : {-width * 0.5f, 0.0f, width * 0.5f}) {
                    const glm::vec2 p = start + dir * u + side * v;
                    const float h = baseHeight(p.x, p.y);
                    sum += h;
                    sum2 += h * h;
                    ++n;
                }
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

void TerrainMap::markDirty(glm::vec2 min, glm::vec2 max) {
    m_dirty.push_back({min, max});
    ++m_revision;
}

std::vector<TerrainMap::Rect> TerrainMap::takeDirty() { return std::exchange(m_dirty, {}); }

// --- .terrain files ------------------------------------------------------------------
// Little-endian binary:
//   "VXTR", u32 version, i32 samplesX, i32 samplesZ, f32 cellSize,
//   u32 noiseParamBytes, TerrainNoiseParams fields (u32 seed, then f32s in declaration order),
//   then the layers, row-major with x fastest:
//   version 2: heights as 16-bit steps of 1/32 m (value - 32768), each stored as the
//              difference from the sample to its left (the first of a row: from the sample
//              above), zigzag + LEB128 varint coded; paint as runs of (u8 value, varint count).
//   version 1: f32 heights[], u8 paint[].

namespace {
constexpr uint32_t kVersion = 2;
template <class T> void put(std::ofstream& f, const T& v) { f.write(reinterpret_cast<const char*>(&v), sizeof(T)); }
template <class T> bool get(std::ifstream& f, T& v) { return bool(f.read(reinterpret_cast<char*>(&v), sizeof(T))); }

void putVarint(std::vector<uint8_t>& out, uint32_t v) {
    while (v >= 0x80) {
        out.push_back(uint8_t(v | 0x80));
        v >>= 7;
    }
    out.push_back(uint8_t(v));
}

// Reads from an in-memory chunk of the file. Fails softly (returns false) on truncation.
struct Reader {
    std::ifstream& f;
    std::vector<uint8_t> buf;
    size_t pos = 0;
    bool fill() {
        buf.resize(1 << 20);
        f.read(reinterpret_cast<char*>(buf.data()), std::streamsize(buf.size()));
        buf.resize(size_t(f.gcount()));
        pos = 0;
        return !buf.empty();
    }
    bool byte(uint8_t& b) {
        if (pos == buf.size() && !fill()) return false;
        b = buf[pos++];
        return true;
    }
    bool varint(uint32_t& v) {
        v = 0;
        for (int shift = 0; shift < 35; shift += 7) {
            uint8_t b;
            if (!byte(b)) return false;
            v |= uint32_t(b & 0x7F) << shift;
            if (!(b & 0x80)) return true;
        }
        return false;
    }
};

// Field list shared by save and load, so they can't drift apart.
template <class F> void forEachNoiseFloat(TerrainNoiseParams& p, F&& f) {
    for (float* v : {&p.baseHeight, &p.warp, &p.continentalScale, &p.continentalHeight, &p.hillScale, &p.hillHeight,
                     &p.bumpScale, &p.bumpHeight, &p.mountainScale, &p.mountainHeight, &p.mountainStart,
                     &p.mountainFull, &p.flatRadius, &p.flatBlend, &p.detailScale, &p.detailHeight})
        f(*v);
}
} // namespace

bool TerrainMap::save(const std::string& path) const {
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        log::error("terrain: cannot write ", path);
        return false;
    }
    auto lock = readLock();
    f.write("VXTR", 4);
    put(f, kVersion);
    put(f, int32_t(m_samples.x));
    put(f, int32_t(m_samples.y));
    put(f, m_cell);
    TerrainNoiseParams p = m_noise;
    uint32_t bytes = 4;
    forEachNoiseFloat(p, [&](float&) { bytes += 4; });
    put(f, bytes);
    put(f, p.seed);
    forEachNoiseFloat(p, [&](float& v) { put(f, v); });

    const size_t W = size_t(m_samples.x);
    std::vector<uint8_t> out;
    out.reserve(W * 2 + 16);
    for (size_t k = 0; k < size_t(m_samples.y); ++k) {
        out.clear();
        const uint16_t* row = &m_heights[k * W];
        int prev = k == 0 ? 32768 : int(m_heights[(k - 1) * W]);
        for (size_t i = 0; i < W; ++i) {
            const int d = int(row[i]) - prev;
            putVarint(out, uint32_t((d << 1) ^ (d >> 31)));
            prev = row[i];
        }
        f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    }
    out.clear();
    for (size_t i = 0; i < m_paint.size();) {
        size_t run = 1;
        while (i + run < m_paint.size() && m_paint[i + run] == m_paint[i] && run < 0xFFFFFFFFu) ++run;
        out.push_back(m_paint[i]);
        putVarint(out, uint32_t(run));
        i += run;
        if (out.size() > (1 << 20)) {
            f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
            out.clear();
        }
    }
    f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    if (!f) {
        log::error("terrain: write failed for ", path);
        return false;
    }
    log::info("terrain: saved ", path, " (", m_samples.x, "x", m_samples.y, " samples)");
    return true;
}

std::optional<TerrainMap> TerrainMap::load(const std::string& path, std::atomic<float>* progress) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        log::error("terrain: cannot open ", path);
        return std::nullopt;
    }
    char magic[4];
    uint32_t version = 0, bytes = 0;
    int32_t sx = 0, sz = 0;
    float cell = 0.0f;
    if (!f.read(magic, 4) || std::memcmp(magic, "VXTR", 4) != 0 || !get(f, version) || version < 1 ||
        version > kVersion || !get(f, sx) || !get(f, sz) || !get(f, cell) || !get(f, bytes) || sx < 2 || sz < 2 ||
        sx > kMaxSamples || sz > kMaxSamples || !(cell > 0.0f) || bytes > 4096) {
        log::error("terrain: ", path, " is not a .terrain file this version can read");
        return std::nullopt;
    }
    TerrainNoiseParams p;
    std::streamoff paramsStart = f.tellg();
    get(f, p.seed);
    forEachNoiseFloat(p, [&](float& v) { get(f, v); });
    f.seekg(paramsStart + std::streamoff(bytes)); // skip fields from newer writers

    TerrainMap map(glm::vec2(float(sx - 1), float(sz - 1)) * cell, cell);
    map.m_samples = {sx, sz};
    const size_t W = size_t(sx), count = size_t(sx) * size_t(sz);
    map.m_heights.assign(count, encode(0.0f));
    map.m_paint.assign(count, 0);
    map.m_noise = p;
    map.m_detail = Noise2D(p.seed ^ 0x9E3779B9u);
    bool ok = true;
    if (version == 1) {
        std::vector<float> row(W);
        for (size_t k = 0; k < size_t(sz) && ok; ++k) {
            ok = bool(f.read(reinterpret_cast<char*>(row.data()), std::streamsize(W * sizeof(float))));
            for (size_t i = 0; i < W; ++i) map.m_heights[k * W + i] = encode(row[i]);
            if (progress) progress->store(0.9f * float(k + 1) / float(sz), std::memory_order_relaxed);
        }
        ok = ok && bool(f.read(reinterpret_cast<char*>(map.m_paint.data()), std::streamsize(count)));
    } else {
        Reader r{f, {}, 0};
        for (size_t k = 0; k < size_t(sz) && ok; ++k) {
            int prev = k == 0 ? 32768 : int(map.m_heights[(k - 1) * W]);
            for (size_t i = 0; i < W; ++i) {
                uint32_t z;
                if (!r.varint(z)) { ok = false; break; }
                prev += int(z >> 1) ^ -int(z & 1);
                map.m_heights[k * W + i] = uint16_t(prev);
            }
            if (progress && (k & 63) == 0) progress->store(0.9f * float(k + 1) / float(sz), std::memory_order_relaxed);
        }
        for (size_t i = 0; i < count && ok;) {
            uint8_t v;
            uint32_t run;
            if (!r.byte(v) || !r.varint(run) || run == 0 || run > count - i) { ok = false; break; }
            std::fill_n(map.m_paint.begin() + std::ptrdiff_t(i), run, v);
            i += run;
        }
    }
    if (!ok) {
        log::error("terrain: ", path, " is truncated or damaged");
        return std::nullopt;
    }
    for (auto& v : map.m_paint) v = std::min<uint8_t>(v, uint8_t(TerrainPaint::Count) - 1);
    map.m_dirty = {{map.minCorner(), map.maxCorner()}};
    if (progress) progress->store(1.0f);
    log::info("terrain: loaded ", path, " (", sx, "x", sz, " samples, ", cell, " m)");
    return map;
}

} // namespace voxel
