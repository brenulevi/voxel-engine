#include "voxel/io/VoxFile.h"
#include "voxel/core/Log.h"
#include <array>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <unordered_map>

// .vox format reference: https://github.com/ephtracy/voxel-model/blob/master/MagicaVoxel-file-format-vox.txt

namespace voxel::vox {
namespace {

using Dict = std::map<std::string, std::string>;

class Reader {
public:
    Reader(const uint8_t* data, size_t size) : m_data(data), m_size(size) {}

    bool ok() const { return m_ok; }
    size_t pos() const { return m_pos; }
    size_t remaining() const { return m_size - m_pos; }
    void seek(size_t p) { if (p > m_size) m_ok = false; else m_pos = p; }

    bool bytes(void* out, size_t n) {
        if (!m_ok || n > remaining()) return m_ok = false;
        std::memcpy(out, m_data + m_pos, n);
        m_pos += n;
        return true;
    }
    int32_t i32() { uint8_t b[4]{}; bytes(b, 4); return int32_t(uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24); }
    uint8_t u8() { uint8_t b = 0; bytes(&b, 1); return b; }
    std::string id() { char c[4]{}; bytes(c, 4); return std::string(c, 4); }
    std::string str() {
        int32_t n = i32();
        if (n < 0 || size_t(n) > remaining()) { m_ok = false; return {}; }
        std::string s(size_t(n), '\0');
        bytes(s.data(), size_t(n));
        return s;
    }
    Dict dict() {
        Dict d;
        int32_t n = i32();
        for (int32_t i = 0; i < n && m_ok; ++i) {
            std::string k = str();
            d[k] = str();
        }
        return d;
    }

private:
    const uint8_t* m_data;
    size_t m_size;
    size_t m_pos = 0;
    bool m_ok = true;
};

struct RawModel {
    glm::ivec3 size{0}; // vox space (Z-up)
    std::vector<std::array<uint8_t, 4>> voxels; // x, y, z, colorIndex
};

struct Node {
    enum class Type { Transform, Group, Shape } type;
    glm::ivec3 translation{0};
    std::vector<int> children; // node ids, or model ids for shapes
};

// vox (x, y, z) Z-up  ->  engine (x, z, -y) Y-up
glm::ivec3 voxToEngineDims(glm::ivec3 s) { return {s.x, s.z, s.y}; }
glm::ivec3 voxToEngineCell(glm::ivec3 p, glm::ivec3 size) { return {p.x, p.z, size.y - 1 - p.y}; }

void write32(std::ostream& o, int32_t v) {
    uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    o.write(reinterpret_cast<char*>(b), 4);
}

} // namespace

std::vector<VoxelObject> load(const std::string& path, float voxelSize) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        log::error("vox: cannot open ", path);
        return {};
    }
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Reader r(buf.data(), buf.size());

    if (r.id() != "VOX ") {
        log::error("vox: ", path, " is not a .vox file");
        return {};
    }
    r.i32(); // version
    if (r.id() != "MAIN") {
        log::error("vox: ", path, " has no MAIN chunk");
        return {};
    }
    r.i32(); // MAIN content size (0)
    const size_t childrenEnd = r.pos() + 4 + size_t(r.i32());

    std::vector<RawModel> models;
    std::unordered_map<int, Node> nodes;
    Palette palette = Palette::defaultPalette();
    bool hasPalette = false;
    std::array<Material, 256> materials{};
    bool hasMaterials = false;

    while (r.ok() && r.pos() + 12 <= std::min(childrenEnd, buf.size())) {
        std::string id = r.id();
        int32_t contentSize = r.i32();
        int32_t childSize = r.i32();
        if (contentSize < 0 || childSize < 0 || size_t(contentSize) > r.remaining()) break;
        const size_t next = r.pos() + size_t(contentSize) + size_t(childSize);

        if (id == "SIZE") {
            RawModel m;
            m.size.x = r.i32();
            m.size.y = r.i32();
            m.size.z = r.i32();
            models.push_back(std::move(m));
        } else if (id == "XYZI" && !models.empty()) {
            int32_t n = r.i32();
            if (n < 0 || size_t(n) * 4 > r.remaining()) break;
            auto& v = models.back().voxels;
            v.resize(size_t(n));
            r.bytes(v.data(), size_t(n) * 4);
        } else if (id == "RGBA") {
            // File entry i is color index i + 1; index 0 is empty.
            for (int i = 0; i < 256; ++i) {
                glm::u8vec4 c;
                c.r = r.u8(); c.g = r.u8(); c.b = r.u8(); c.a = r.u8();
                if (i < 255) palette.colors[size_t(i) + 1] = c;
            }
            palette.colors[0] = {0, 0, 0, 0};
            hasPalette = true;
        } else if (id == "MATL") {
            // Material per color index: map MagicaVoxel's render types onto engine materials.
            int matId = r.i32();
            Dict d = r.dict();
            if (matId > 0 && matId < 256) {
                const std::string& type = d["_type"];
                Material m = Material::Generic;
                if (type == "_metal") m = Material::Metal;
                else if (type == "_glass" || type == "_blend") m = Material::Glass;
                else if (type == "_emit") m = Material::Light;
                materials[size_t(matId)] = m;
                hasMaterials = true;
            }
        } else if (id == "nTRN") {
            int nodeId = r.i32();
            r.dict();
            Node n{Node::Type::Transform, {}, {}};
            n.children.push_back(r.i32());
            r.i32(); // reserved
            r.i32(); // layer
            int32_t frames = r.i32();
            for (int32_t f = 0; f < frames && r.ok(); ++f) {
                Dict d = r.dict();
                if (f == 0 && d.count("_t")) {
                    std::istringstream ss(d["_t"]);
                    ss >> n.translation.x >> n.translation.y >> n.translation.z;
                }
                if (f == 0 && d.count("_r") && d["_r"] != "4") // 4 = identity
                    log::warn("vox: ", path, " uses model rotations, which are not supported yet");
            }
            nodes[nodeId] = std::move(n);
        } else if (id == "nGRP") {
            int nodeId = r.i32();
            r.dict();
            Node n{Node::Type::Group, {}, {}};
            int32_t count = r.i32();
            for (int32_t i = 0; i < count && r.ok(); ++i) n.children.push_back(r.i32());
            nodes[nodeId] = std::move(n);
        } else if (id == "nSHP") {
            int nodeId = r.i32();
            r.dict();
            Node n{Node::Type::Shape, {}, {}};
            int32_t count = r.i32();
            for (int32_t i = 0; i < count && r.ok(); ++i) {
                n.children.push_back(r.i32());
                r.dict();
            }
            nodes[nodeId] = std::move(n);
        }
        // Other chunks (PACK, MATL, LAYR, rOBJ, rCAM, NOTE, IMAP) are skipped for now.
        r.seek(next);
    }

    if (!r.ok()) log::warn("vox: ", path, " looks truncated or corrupt; loading what was read");
    if (!hasPalette) log::warn("vox: ", path, " has no palette, using the default");
    if (hasMaterials) palette.materials = materials;

    // Model id -> accumulated translation (vox space), from the scene graph.
    std::vector<glm::ivec3> modelTranslation(models.size(), glm::ivec3(0));
    std::vector<bool> placed(models.size(), false);
    std::function<void(int, glm::ivec3, int)> walk = [&](int id, glm::ivec3 t, int depth) {
        auto it = nodes.find(id);
        if (it == nodes.end() || depth > 64) return;
        const Node& n = it->second;
        if (n.type == Node::Type::Transform) t += n.translation;
        if (n.type == Node::Type::Shape) {
            for (int m : n.children)
                if (m >= 0 && size_t(m) < models.size()) { modelTranslation[size_t(m)] = t; placed[size_t(m)] = true; }
            return;
        }
        for (int c : n.children) walk(c, t, depth + 1);
    };
    walk(0, glm::ivec3(0), 0);

    std::vector<VoxelObject> objects;
    objects.reserve(models.size());
    for (size_t i = 0; i < models.size(); ++i) {
        const RawModel& m = models[i];
        if (glm::any(glm::lessThanEqual(m.size, glm::ivec3(0)))) continue;
        VoxelObject obj(voxToEngineDims(m.size), voxelSize);
        obj.name = path.substr(path.find_last_of("/\\") + 1) + (models.size() > 1 ? "#" + std::to_string(i) : "");
        obj.setPalette(palette);
        for (const auto& v : m.voxels) {
            glm::ivec3 p(v[0], v[1], v[2]);
            obj.set(voxToEngineCell(p, m.size), v[3]);
        }
        const glm::ivec3 t = modelTranslation[i];
        obj.position = glm::vec3(t.x, t.z, -t.y) * voxelSize;
        objects.push_back(std::move(obj));
    }

    log::info("vox: loaded ", objects.size(), " model(s) from ", path);
    return objects;
}

bool save(const std::string& path, const VoxelObject& object) {
    const glm::ivec3 d = object.dims();
    const glm::ivec3 voxSize(d.x, d.z, d.y); // engine -> vox (Z-up)
    if (glm::any(glm::greaterThan(voxSize, glm::ivec3(256)))) {
        log::error("vox: ", object.name, " is larger than 256 voxels on an axis; .vox can't store it as one model");
        return false;
    }

    std::vector<uint8_t> xyzi;
    xyzi.reserve(object.solidCount() * 4);
    for (int z = 0; z < d.z; ++z)
        for (int y = 0; y < d.y; ++y)
            for (int x = 0; x < d.x; ++x)
                if (uint8_t v = object.get({x, y, z}))
                    xyzi.insert(xyzi.end(), {uint8_t(x), uint8_t(d.z - 1 - z), uint8_t(y), v});

    std::ofstream o(path, std::ios::binary);
    if (!o) {
        log::error("vox: cannot write ", path);
        return false;
    }
    const int32_t sizeChunk = 12 + 12;
    const int32_t xyziChunk = 12 + 4 + int32_t(xyzi.size());
    const int32_t rgbaChunk = 12 + 1024;

    o.write("VOX ", 4);
    write32(o, 150);
    o.write("MAIN", 4);
    write32(o, 0);
    write32(o, sizeChunk + xyziChunk + rgbaChunk);

    o.write("SIZE", 4); write32(o, 12); write32(o, 0);
    write32(o, voxSize.x); write32(o, voxSize.y); write32(o, voxSize.z);

    o.write("XYZI", 4); write32(o, 4 + int32_t(xyzi.size())); write32(o, 0);
    write32(o, int32_t(xyzi.size() / 4));
    o.write(reinterpret_cast<const char*>(xyzi.data()), std::streamsize(xyzi.size()));

    o.write("RGBA", 4); write32(o, 1024); write32(o, 0);
    for (int i = 1; i <= 256; ++i) {
        glm::u8vec4 c = i < 256 ? object.palette().colors[size_t(i)] : glm::u8vec4(0);
        o.write(reinterpret_cast<const char*>(&c), 4);
    }
    return bool(o);
}

} // namespace voxel::vox
