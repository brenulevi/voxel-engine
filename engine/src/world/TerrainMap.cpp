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

TerrainMap::TerrainMap(glm::vec2 sizeMeters, float cellSize)
    : m_samples(glm::clamp(glm::ivec2(glm::round(sizeMeters / cellSize)) + 1, glm::ivec2(2), glm::ivec2(kMaxSamples))),
      m_cell(cellSize),
      m_heights(size_t(m_samples.x) * size_t(m_samples.y), encode(0.0f)),
      m_paint(m_heights.size(), uint8_t(0)) {
    resetWater();
    markDirty(minCorner(), maxCorner());
}

void TerrainMap::resetWater() {
    m_waterSamples = (m_samples - 1 + kWaterStep - 1) / kWaterStep + 1;
    m_water.clear();
    m_waterAny = false;
}

TerrainMap::TerrainMap(TerrainMap&& o) noexcept
    : m_samples(o.m_samples), m_cell(o.m_cell), m_heights(std::move(o.m_heights)), m_paint(std::move(o.m_paint)),
      m_userData(std::move(o.m_userData)), m_waterSamples(o.m_waterSamples), m_water(std::move(o.m_water)),
      m_waterAny(o.m_waterAny), m_style(std::move(o.m_style)), m_dirty(std::move(o.m_dirty)), m_revision(o.m_revision) {}

TerrainMap& TerrainMap::operator=(TerrainMap&& o) noexcept {
    if (this != &o) {
        std::unique_lock lock(m_mutex);
        m_samples = o.m_samples;
        m_cell = o.m_cell;
        m_heights = std::move(o.m_heights);
        m_paint = std::move(o.m_paint);
        m_userData = std::move(o.m_userData);
        m_waterSamples = o.m_waterSamples;
        m_water = std::move(o.m_water);
        m_waterAny = o.m_waterAny;
        m_style = std::move(o.m_style);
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

const TerrainStyle& TerrainMap::style() const {
    static const TerrainStyle kDefault;
    return m_style ? *m_style : kDefault;
}

float TerrainMap::height(float x, float z) const {
    const float h = baseHeight(x, z);
    return m_style ? h + m_style->detail(x, z, paint(x, z)) : h;
}

uint8_t TerrainMap::paint(float x, float z) const {
    const glm::vec2 g = glm::round((glm::vec2(x, z) - minCorner()) / m_cell);
    const glm::ivec2 c = glm::clamp(glm::ivec2(g), glm::ivec2(0), m_samples - 1);
    return m_paint[size_t(c.y) * size_t(m_samples.x) + size_t(c.x)];
}

float TerrainMap::waterLevel(float x, float z) const {
    if (!m_waterAny) return kNoWater;
    const float wc = waterCellSize();
    const glm::vec2 c = glm::clamp((glm::vec2(x, z) - minCorner()) / wc, glm::vec2(0.0f), glm::vec2(m_waterSamples - 1));
    const int i = std::min(int(c.x), m_waterSamples.x - 2), k = std::min(int(c.y), m_waterSamples.y - 2);
    const float fx = c.x - float(i), fz = c.y - float(k);
    const size_t W = size_t(m_waterSamples.x);
    const uint16_t q[4] = {m_water[size_t(k) * W + size_t(i)], m_water[size_t(k) * W + size_t(i + 1)],
                           m_water[size_t(k + 1) * W + size_t(i)], m_water[size_t(k + 1) * W + size_t(i + 1)]};
    const float w[4] = {(1 - fx) * (1 - fz), fx * (1 - fz), (1 - fx) * fz, fx * fz};
    // Bilinear over the corners that have water (renormalized), so the surface doesn't sag toward
    // dry corners along a shore.
    float sum = 0.0f, wsum = 0.0f;
    for (int n = 0; n < 4; ++n)
        if (q[n]) {
            sum += decode(q[n]) * (w[n] + 1e-6f);
            wsum += w[n] + 1e-6f;
        }
    return wsum > 0.0f ? sum / wsum : kNoWater;
}

void TerrainMap::generateWater(const std::function<float(glm::vec2)>& levelAt) {
    std::unique_lock lock(m_mutex);
    resetWater();
    if (levelAt) {
        const size_t W = size_t(m_waterSamples.x);
        m_water.assign(W * size_t(m_waterSamples.y), 0);
        const glm::vec2 lo = minCorner();
        const float wc = waterCellSize();
        const int threads = std::max(1, int(std::thread::hardware_concurrency()));
        std::vector<std::future<bool>> jobs;
        for (int t = 0; t < threads; ++t)
            jobs.push_back(std::async(std::launch::async, [&, t] {
                bool any = false;
                for (int k = t; k < m_waterSamples.y; k += threads)
                    for (int i = 0; i < m_waterSamples.x; ++i) {
                        const float l = levelAt(lo + glm::vec2(float(i), float(k)) * wc);
                        if (l <= kNoWater * 0.5f) continue;
                        m_water[size_t(k) * W + size_t(i)] = std::max<uint16_t>(encode(l), 1);
                        any = true;
                    }
                return any;
            }));
        for (auto& j : jobs) m_waterAny = j.get() || m_waterAny;
        if (!m_waterAny) m_water.clear();
    }
    lock.unlock();
    markDirty(minCorner(), maxCorner());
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

void TerrainMap::generate(const std::function<float(glm::vec2)>& heightAt, std::atomic<float>* progress) {
    std::unique_lock lock(m_mutex);
    std::atomic<int> rowsDone{0};
    const glm::vec2 lo = minCorner();
    // Rows are independent: split them across threads.
    const int threads = std::max(1, int(std::thread::hardware_concurrency()));
    std::vector<std::future<void>> jobs;
    for (int t = 0; t < threads; ++t)
        jobs.push_back(std::async(std::launch::async, [&, t] {
            for (int k = t; k < m_samples.y; k += threads) {
                for (int i = 0; i < m_samples.x; ++i)
                    m_heights[size_t(k) * size_t(m_samples.x) + size_t(i)] =
                        encode(heightAt(lo + glm::vec2(float(i), float(k)) * m_cell));
                const int done = ++rowsDone;
                if (progress) progress->store(float(done) / float(m_samples.y), std::memory_order_relaxed);
            }
        }));
    for (auto& j : jobs) j.get();
    std::fill(m_paint.begin(), m_paint.end(), uint8_t(0));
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
                    if (w > 0.15f) m_paint[idx] = b.paint;
                    break;
            }
            if (b.brush != Brush::Paint) m_heights[idx] = encodeDithered(h, uint32_t(idx) * 0x85EBCA6Bu ^ frameHash);
        }
    lock.unlock();
    markDirty(b.center - b.radius, b.center + b.radius);
}

void TerrainMap::editRegion(glm::vec2 min, glm::vec2 max, const std::function<void(glm::vec2, float&, uint8_t&)>& edit) {
    const glm::vec2 lo = minCorner();
    const glm::ivec2 i0 = glm::clamp(glm::ivec2(glm::floor((min - lo) / m_cell)), glm::ivec2(0), m_samples - 1);
    const glm::ivec2 i1 = glm::clamp(glm::ivec2(glm::ceil((max - lo) / m_cell)), glm::ivec2(0), m_samples - 1);
    std::unique_lock lock(m_mutex);
    for (int k = i0.y; k <= i1.y; ++k)
        for (int i = i0.x; i <= i1.x; ++i) {
            const size_t idx = size_t(k) * size_t(m_samples.x) + size_t(i);
            const float before = decode(m_heights[idx]);
            float h = before;
            edit(lo + glm::vec2(float(i), float(k)) * m_cell, h, m_paint[idx]);
            if (h != before) m_heights[idx] = encode(h);
        }
    lock.unlock();
    markDirty(min, max);
}

void TerrainMap::markDirty(glm::vec2 min, glm::vec2 max) {
    m_dirty.push_back({min, max});
    ++m_revision;
}

std::vector<TerrainMap::Rect> TerrainMap::takeDirty() { return std::exchange(m_dirty, {}); }

// --- .terrain files ------------------------------------------------------------------
// Little-endian binary:
//   "VXTR", u32 version, i32 samplesX, i32 samplesZ, f32 cellSize,
//   u32 userDataBytes, the game's user data (e.g. its generator settings; at most 4096 bytes),
//   then the layers, row-major with x fastest:
//   version 2: heights as 16-bit steps of 1/32 m (value - 32768), each stored as the
//              difference from the sample to its left (the first of a row: from the sample
//              above), zigzag + LEB128 varint coded; paint as runs of (u8 value, varint count).
//   version 3: then u8 hasWater; if 1, the water layer (waterSamples, derived from the size) coded
//              like the heights, with 0 = no water.
//   version 1: f32 heights[], u8 paint[].

namespace {
constexpr uint32_t kVersion = 3;

// Delta + zigzag + varint coding of a row-major uint16 grid (see the format above).
void putGrid(std::ofstream& f, const uint16_t* data, size_t W, size_t H);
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

void putGrid(std::ofstream& f, const uint16_t* data, size_t W, size_t H) {
    std::vector<uint8_t> out;
    out.reserve(W * 2 + 16);
    for (size_t k = 0; k < H; ++k) {
        out.clear();
        const uint16_t* row = data + k * W;
        int prev = k == 0 ? 32768 : int(data[(k - 1) * W]);
        for (size_t i = 0; i < W; ++i) {
            const int d = int(row[i]) - prev;
            putVarint(out, uint32_t((d << 1) ^ (d >> 31)));
            prev = row[i];
        }
        f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    }
}

bool readGrid(Reader& r, uint16_t* data, size_t W, size_t H, std::atomic<float>* progress) {
    for (size_t k = 0; k < H; ++k) {
        int prev = k == 0 ? 32768 : int(data[(k - 1) * W]);
        for (size_t i = 0; i < W; ++i) {
            uint32_t z;
            if (!r.varint(z)) return false;
            prev += int(z >> 1) ^ -int(z & 1);
            data[k * W + i] = uint16_t(prev);
        }
        if (progress && (k & 63) == 0) progress->store(0.9f * float(k + 1) / float(H), std::memory_order_relaxed);
    }
    return true;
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
    const uint32_t bytes = uint32_t(std::min<size_t>(m_userData.size(), 4096));
    put(f, bytes);
    f.write(reinterpret_cast<const char*>(m_userData.data()), std::streamsize(bytes));

    putGrid(f, m_heights.data(), size_t(m_samples.x), size_t(m_samples.y));
    std::vector<uint8_t> out;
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
    put(f, uint8_t(m_waterAny ? 1 : 0));
    if (m_waterAny) putGrid(f, m_water.data(), size_t(m_waterSamples.x), size_t(m_waterSamples.y));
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
    std::vector<uint8_t> userData(bytes);
    if (bytes && !f.read(reinterpret_cast<char*>(userData.data()), std::streamsize(bytes))) {
        log::error("terrain: ", path, " is truncated");
        return std::nullopt;
    }

    TerrainMap map(glm::vec2(float(sx - 1), float(sz - 1)) * cell, cell);
    map.m_samples = {sx, sz};
    map.resetWater();
    const size_t W = size_t(sx), count = size_t(sx) * size_t(sz);
    map.m_heights.assign(count, encode(0.0f));
    map.m_paint.assign(count, 0);
    map.m_userData = std::move(userData);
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
        ok = readGrid(r, map.m_heights.data(), W, size_t(sz), progress);
        for (size_t i = 0; i < count && ok;) {
            uint8_t v;
            uint32_t run;
            if (!r.byte(v) || !r.varint(run) || run == 0 || run > count - i) { ok = false; break; }
            std::fill_n(map.m_paint.begin() + std::ptrdiff_t(i), run, v);
            i += run;
        }
        uint8_t hasWater = 0;
        if (ok && version >= 3) ok = r.byte(hasWater);
        if (ok && hasWater) {
            const size_t ww = size_t(map.m_waterSamples.x), wh = size_t(map.m_waterSamples.y);
            map.m_water.assign(ww * wh, 0);
            ok = readGrid(r, map.m_water.data(), ww, wh, nullptr);
            map.m_waterAny = ok;
        }
    }
    if (!ok) {
        log::error("terrain: ", path, " is truncated or damaged");
        return std::nullopt;
    }
    map.m_dirty = {{map.minCorner(), map.maxCorner()}};
    if (progress) progress->store(1.0f);
    log::info("terrain: loaded ", path, " (", sx, "x", sz, " samples, ", cell, " m)");
    return map;
}

} // namespace voxel
