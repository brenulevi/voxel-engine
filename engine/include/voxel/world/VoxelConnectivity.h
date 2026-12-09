#pragma once
#include <cstdint>
#include <utility>
#include <vector>
#include <glm/glm.hpp>

namespace voxel {

class VoxelObject;

// Connected components of an object's solid voxels (6-connectivity), computed per chunk and
// stitched together across chunk faces. Only edited chunks are re-labelled, so finding loose
// pieces after a blast costs roughly "chunks touched" instead of "whole object".
class VoxelConnectivity {
public:
    struct Component {
        glm::ivec3 min, max; // inclusive, object grid coordinates
        uint32_t count = 0;
        bool anchored = false; // touches the bottom layer of the grid (resting on the ground)
    };

    struct Island {
        std::vector<std::pair<int, uint16_t>> parts; // (chunk index, local component id >= 1)
        glm::ivec3 min{0}, max{0};                    // inclusive
        size_t count = 0;
        bool anchored = false;
    };

    // Re-label the given chunks (all chunks on first use or after the object was resized).
    void rebuild(const VoxelObject& object, const std::vector<int>& chunks);

    // Stitch chunk components into islands.
    std::vector<Island> islands(const VoxelObject& object) const;

    // Local component id (0 = empty) of a voxel, by chunk and position inside the chunk.
    uint16_t label(int chunk, glm::ivec3 local) const;

private:
    struct Chunk {
        std::vector<uint16_t> labels; // 16^3, 0 = empty
        std::vector<Component> components; // index = label - 1
    };
    void labelChunk(const VoxelObject& object, int chunk);

    std::vector<Chunk> m_chunks;
};

} // namespace voxel
