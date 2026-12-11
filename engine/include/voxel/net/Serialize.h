#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace voxel::net {

// Little-endian binary writer for network messages.
class ByteWriter {
public:
    std::vector<uint8_t> data;

    void u8(uint8_t v) { data.push_back(v); }
    void u16(uint16_t v) { raw(&v, 2); }
    void u32(uint32_t v) { raw(&v, 4); }
    void u64(uint64_t v) { raw(&v, 8); }
    void i16(int16_t v) { raw(&v, 2); }
    void f32(float v) { raw(&v, 4); }
    void f64(double v) { raw(&v, 8); }
    void vec3(const glm::vec3& v) { f32(v.x); f32(v.y); f32(v.z); }
    // Unit quaternion in 7 bytes: the largest component is dropped (smallest three, 16 bits each).
    void quat(glm::quat q) {
        q = glm::normalize(q);
        float c[4] = {q.x, q.y, q.z, q.w};
        int largest = 0;
        for (int i = 1; i < 4; ++i)
            if (std::abs(c[i]) > std::abs(c[largest])) largest = i;
        const float sign = c[largest] < 0.0f ? -1.0f : 1.0f;
        u8(uint8_t(largest));
        for (int i = 0; i < 4; ++i)
            if (i != largest) i16(int16_t(std::lround(std::clamp(c[i] * sign * 1.41421356f, -1.0f, 1.0f) * 32767.0f)));
    }
    void bytes(std::span<const uint8_t> b) { data.insert(data.end(), b.begin(), b.end()); }
    void string(const std::string& s) {
        u16(uint16_t(std::min<size_t>(s.size(), 65535)));
        data.insert(data.end(), s.begin(), s.begin() + std::min<size_t>(s.size(), 65535));
    }
    size_t size() const { return data.size(); }

private:
    void raw(const void* p, size_t n) { // the engine targets little-endian machines (x86, ARM)
        const auto* b = static_cast<const uint8_t*>(p);
        data.insert(data.end(), b, b + n);
    }
};

// Reader for ByteWriter data. Reading past the end returns zeros and clears ok().
class ByteReader {
public:
    ByteReader(std::span<const uint8_t> d) : m_data(d) {}
    ByteReader(const uint8_t* p, size_t n) : m_data(p, n) {}

    uint8_t u8() { uint8_t v = 0; raw(&v, 1); return v; }
    uint16_t u16() { uint16_t v = 0; raw(&v, 2); return v; }
    uint32_t u32() { uint32_t v = 0; raw(&v, 4); return v; }
    uint64_t u64() { uint64_t v = 0; raw(&v, 8); return v; }
    int16_t i16() { int16_t v = 0; raw(&v, 2); return v; }
    float f32() { float v = 0; raw(&v, 4); return v; }
    double f64() { double v = 0; raw(&v, 8); return v; }
    glm::vec3 vec3() { glm::vec3 v; v.x = f32(); v.y = f32(); v.z = f32(); return v; }
    glm::quat quat() {
        const int largest = u8() & 3;
        float c[4];
        float sum = 0.0f;
        for (int i = 0; i < 4; ++i) {
            if (i == largest) continue;
            c[i] = float(i16()) / 32767.0f / 1.41421356f;
            sum += c[i] * c[i];
        }
        c[largest] = std::sqrt(std::max(0.0f, 1.0f - sum));
        return glm::normalize(glm::quat(c[3], c[0], c[1], c[2]));
    }
    std::span<const uint8_t> bytes(size_t n) {
        if (m_pos + n > m_data.size()) { m_ok = false; m_pos = m_data.size(); return {}; }
        auto s = m_data.subspan(m_pos, n);
        m_pos += n;
        return s;
    }
    std::span<const uint8_t> rest() { return bytes(remaining()); }
    std::string string() {
        auto b = bytes(u16());
        return std::string(b.begin(), b.end());
    }
    size_t remaining() const { return m_data.size() - m_pos; }
    bool ok() const { return m_ok; }

private:
    void raw(void* p, size_t n) {
        if (m_pos + n > m_data.size()) { m_ok = false; m_pos = m_data.size(); std::memset(p, 0, n); return; }
        std::memcpy(p, m_data.data() + m_pos, n);
        m_pos += n;
    }
    std::span<const uint8_t> m_data;
    size_t m_pos = 0;
    bool m_ok = true;
};

} // namespace voxel::net
