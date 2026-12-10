#include "voxel/render/Camera.h"
#include "voxel/core/Input.h"
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>

namespace voxel {

glm::vec3 Camera::forward() const {
    if (orientation) return glm::normalize(*orientation * glm::vec3(0, 0, -1));
    return glm::normalize(glm::vec3(-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)));
}

glm::vec3 Camera::right() const {
    if (orientation) return glm::normalize(*orientation * glm::vec3(1, 0, 0));
    return glm::normalize(glm::cross(forward(), glm::vec3(0, 1, 0)));
}

glm::vec3 Camera::up() const { return glm::normalize(glm::cross(right(), forward())); }

glm::mat4 Camera::view() const {
    if (orientation) return glm::lookAt(position, position + forward(), up());
    return glm::lookAt(position, position + forward(), glm::vec3(0, 1, 0));
}

glm::mat4 Camera::projection(float aspect) const {
    // Reversed Z in the 0..1 range: depth 1 at the near plane, 0 at the far plane. With a float
    // depth buffer this keeps precision nearly constant with distance, so hills kilometers away
    // don't flicker against each other. The renderer sets glClipControl to match.
    return glm::perspectiveRH_ZO(fovY, aspect, farPlane, nearPlane);
}

bool FlyCameraController::update(Camera& cam, const Input& input, float dt) {
    const bool looking = !holdToLook || input.mouseDown(GLFW_MOUSE_BUTTON_RIGHT);
    if (!looking) return false;

    glm::vec2 d = input.mouseDelta();
    cam.yaw -= d.x * sensitivity;
    cam.pitch -= d.y * sensitivity;
    cam.pitch = std::clamp(cam.pitch, glm::radians(-89.0f), glm::radians(89.0f));

    if (input.scrollDelta() != 0.0f)
        speed = std::clamp(speed * std::pow(1.2f, input.scrollDelta()), 0.5f, 500.0f);

    glm::vec3 move(0.0f);
    if (input.keyDown(GLFW_KEY_W)) move += cam.forward();
    if (input.keyDown(GLFW_KEY_S)) move -= cam.forward();
    if (input.keyDown(GLFW_KEY_D)) move += cam.right();
    if (input.keyDown(GLFW_KEY_A)) move -= cam.right();
    if (input.keyDown(GLFW_KEY_E)) move.y += 1.0f;
    if (input.keyDown(GLFW_KEY_Q)) move.y -= 1.0f;

    if (glm::dot(move, move) > 0.0f) {
        float s = speed * (input.keyDown(GLFW_KEY_LEFT_SHIFT) ? 4.0f : 1.0f);
        cam.position += glm::normalize(move) * s * dt;
    }
    return true;
}

} // namespace voxel
