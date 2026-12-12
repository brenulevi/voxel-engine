// Headless world check: generates a map like the game does and writes a top-down picture of it
// (shaded relief, water in blue), then saves and reloads it to check the file round trip.
//   mappreview [size_m] [out.ppm] [seed] [view_m center_x center_z]  (view: picture of a smaller area)
// Also: mappreview --load file.terrain [out.ppm]   (picture of a saved map)
#include "world/NaturalTerrain.h"
#include "voxel/world/TerrainMap.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

namespace {
void writePicture(const voxel::TerrainMap& map, const std::string& path, float view = 0.0f, glm::vec2 at = {}, int px = 1000) {
    std::ofstream f(path, std::ios::binary);
    f << "P6\n" << px << " " << px << "\n255\n";
    const glm::vec2 size = view > 0.0f ? glm::vec2(view) : map.size();
    const glm::vec2 lo = view > 0.0f ? at - size * 0.5f : map.minCorner();
    const float step = size.x / float(px);
    int wet = 0;
    for (int y = 0; y < px; ++y)
        for (int x = 0; x < px; ++x) {
            const float wx = lo.x + (float(x) + 0.5f) * step, wz = lo.y + (float(y) + 0.5f) * step;
            const float h = map.baseHeight(wx, wz);
            const float hx = map.baseHeight(wx + step, wz) - h, hz = map.baseHeight(wx, wz + step) - h;
            const float shade = std::clamp(0.75f - (hx + hz) / step * 1.5f, 0.2f, 1.2f);
            float r, g, b;
            const float w = map.waterLevel(wx, wz);
            if (w > h) {
                const float d = std::min((w - h) / 30.0f, 1.0f);
                r = 40 - 30 * d; g = 120 - 70 * d; b = 170 - 60 * d;
                ++wet;
            } else if (h < w + 1.2f) {
                r = 200; g = 185; b = 135;
            } else {
                const float t = std::clamp(h / 120.0f, 0.0f, 1.0f);
                r = (80 + 120 * t) * shade; g = (125 + 60 * t) * shade; b = (55 + 140 * t) * shade;
            }
            const unsigned char c[3] = {(unsigned char)std::clamp(r, 0.f, 255.f), (unsigned char)std::clamp(g, 0.f, 255.f),
                                        (unsigned char)std::clamp(b, 0.f, 255.f)};
            f.write(reinterpret_cast<const char*>(c), 3);
        }
    std::printf("picture %s: %.1f%% water\n", path.c_str(), 100.0 * wet / double(px * px));
}
} // namespace

int main(int argc, char** argv) {
    using Clock = std::chrono::steady_clock;
    if (argc > 2 && std::strcmp(argv[1], "--load") == 0) {
        auto t0 = Clock::now();
        auto map = voxel::TerrainMap::load(argv[2]);
        if (!map) return 1;
        game::applyNaturalStyle(*map);
        std::printf("loaded in %.0f ms, %dx%d samples, water: %s\n",
                    std::chrono::duration<double, std::milli>(Clock::now() - t0).count(), map->samples().x,
                    map->samples().y, map->hasWater() ? "yes" : "no");
        writePicture(*map, argc > 3 ? argv[3] : "map.ppm");
        return 0;
    }
    const float size = argc > 1 ? float(std::atof(argv[1])) : 20000.0f;
    const std::string out = argc > 2 ? argv[2] : "map.ppm";
    game::TerrainNoiseParams params;
    params.flatRadius = 25.0f; // as the sandbox does
    if (argc > 3) params.seed = uint32_t(std::atoi(argv[3]));
    const float cell = size <= 512 ? 0.4f : size <= 2048 ? 0.5f : size <= 8192 ? 1.0f : 2.0f;
    auto t0 = Clock::now();
    voxel::TerrainMap map(glm::vec2(size), cell);
    game::generateNaturalTerrain(map, params);
    std::printf("generated %.0f m at %.1f m in %.0f ms\n", size, cell,
                std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    const game::Runway r = game::findRunwaySite(map, {0.0f, 0.0f}, 900.0f, 24.0f, 70.0f);
    std::printf("runway at (%.0f, %.0f) height %.1f\n", r.start.x, r.start.y, r.height);
    writePicture(map, out);
    if (argc > 6) writePicture(map, out + ".zoom.ppm", float(std::atof(argv[4])), {float(std::atof(argv[5])), float(std::atof(argv[6]))});

    // File round trip.
    const std::string file = out + ".terrain";
    t0 = Clock::now();
    if (!map.save(file)) return 1;
    auto back = voxel::TerrainMap::load(file);
    if (!back) return 1;
    int bad = 0;
    for (int i = 0; i < 2000; ++i) {
        const float x = (float(i % 47) / 47.0f - 0.5f) * size, z = (float(i % 53) / 53.0f - 0.5f) * size * 0.98f;
        if (std::abs(back->baseHeight(x, z) - map.baseHeight(x, z)) > 1e-3f) ++bad;
        if (std::abs(back->waterLevel(x, z) - map.waterLevel(x, z)) > 1e-3f) ++bad;
    }
    std::printf("save + load %.0f ms, mismatches: %d\n", std::chrono::duration<double, std::milli>(Clock::now() - t0).count(), bad);
    { // Fingerprint of the whole map (the saved file), to check that generator changes keep the same world.
        std::ifstream in(file, std::ios::binary);
        uint64_t h = 1469598103934665603ull;
        char buf[1 << 16];
        while (in.read(buf, sizeof(buf)) || in.gcount() > 0)
            for (std::streamsize i = 0; i < in.gcount(); ++i) h = (h ^ uint8_t(buf[i])) * 1099511628211ull;
        std::printf("map fingerprint: %016llx\n", (unsigned long long)h);
    }
    if (!std::getenv("MAPPREVIEW_KEEP")) std::remove(file.c_str());
    return bad == 0 ? 0 : 1;
}
