#pragma once
#include <functional>
#include <glm/vec2.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace game {

struct TerrainNoiseParams;

// The game's world layout on top of the noise landscape: a sea around the map's border, lake basins
// inland, and rivers that drain the land into the lakes and the sea.
//
// Rivers come from the terrain itself: on a coarse grid (40 m) every cell is given the way its water
// leaves toward the sea (a priority flood from the sea inward, which also fills closed basins: those
// become lakes), then the area each cell drains is added up. Cells that drain more than
// riverArea become river; the river network is smoothed, its water surface only ever goes down
// toward the sea, and channels and banks are carved into the fine heights along it.
//
// Built once per map; height() and waterLevel() are then thread-safe (read only).
class WorldLayout {
public:
    // land: the noise landscape before any of this (m). mapMin/mapMax: the map's corners (world x, z).
    WorldLayout(const TerrainNoiseParams& params, glm::vec2 mapMin, glm::vec2 mapMax,
                std::function<float(glm::vec2)> land);

    float height(glm::vec2 p) const;     // final ground height
    float waterLevel(glm::vec2 p) const; // water surface, or voxel::TerrainMap::kNoWater

    // For the log.
    int riverCount() const { return m_riverCount; }
    int lakeCount() const { return m_lakeCount; }

private:
    struct Point { glm::vec2 p; float level, width; bool lake; };
    struct Segment { Point a, b; };
    float shape(glm::vec2 p) const;      // land with the sea and lake basins, before rivers
    float edgeDistance(glm::vec2 p) const;      // to the map's edge, with the coast noise
    float plainEdgeDistance(glm::vec2 p) const; // to the map's edge
    // Nearest river segments around p, within its channel + bank reach.
    template <class F> void forSegments(glm::vec2 p, F&& f) const;
    int cellIndex(glm::vec2 p) const;    // coarse cell holding p, clamped

    struct Lake { glm::vec2 center; float radius; };

    const TerrainNoiseParams& m_p;
    glm::vec2 m_min, m_max;
    std::function<float(glm::vec2)> m_land;
    struct Noises;
    std::shared_ptr<const Noises> m_noise;
    float m_oceanWidth = 0.0f;
    std::vector<Lake> m_basins;

    // Coarse grid.
    float m_cell = 40.0f;
    glm::ivec2 m_n{0};
    std::vector<float> m_lakeLevel;      // lake surface (incl. a ring of shore cells), or kNoWater
    std::vector<uint8_t> m_lakeRing;     // 1 for the shore ring

    // River segments, bucketed.
    std::vector<Segment> m_segments;
    float m_bucket = 128.0f;
    glm::ivec2 m_buckets{0};
    std::vector<std::vector<uint32_t>> m_bucketSegs;
    int m_riverCount = 0, m_lakeCount = 0;
};

} // namespace game
