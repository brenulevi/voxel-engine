#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <optional>

namespace voxel {

class Input;

// Perspective camera. Right-handed, +Y up, looks down -Z at yaw = 0.
class Camera {
public:
    glm::vec3 position{0.0f, 2.0f, 6.0f};
    float yaw = 0.0f;     // radians, around +Y
    float pitch = 0.0f;   // radians
    float fovY = glm::radians(70.0f);
    float nearPlane = 0.05f;
    float farPlane = 2000.0f;
    // Full orientation (looks down its -Z, +Y up), for cameras that roll or loop with a vehicle.
    // When set it replaces yaw and pitch.
    std::optional<glm::quat> orientation;

    glm::vec3 forward() const;
    glm::vec3 right() const;
    glm::vec3 up() const;
    glm::mat4 view() const;
    // Reversed-Z, zero-to-one projection: NDC z is 1 at the near plane and 0 at the far plane.
    // To unproject a screen point, use z = 1 (near) and z = 0 (far).
    glm::mat4 projection(float aspect) const;
};

// Fly controls: mouse to look (always, or while holding right mouse), WASD to move,
// Q/E down/up, Shift faster, scroll wheel changes speed.
class FlyCameraController {
public:
    float speed = 8.0f;
    float sensitivity = 0.0025f;
    bool holdToLook = true; // false: always look and move, no right mouse needed

    // Returns true while the controller wants the cursor captured.
    bool update(Camera& camera, const Input& input, float dt);
};

} // namespace voxel
