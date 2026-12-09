#include "voxel/core/Input.h"
#include <GLFW/glfw3.h>

namespace voxel {

static bool inRange(int i, int n) { return i >= 0 && i < n; }

bool Input::keyDown(int key) const { return inRange(key, kMaxKeys) && m_keys[key]; }
bool Input::keyPressed(int key) const { return inRange(key, kMaxKeys) && m_keys[key] && !m_prevKeys[key]; }
bool Input::keyReleased(int key) const { return inRange(key, kMaxKeys) && !m_keys[key] && m_prevKeys[key]; }

bool Input::mouseDown(int b) const { return inRange(b, kMaxButtons) && m_buttons[b]; }
bool Input::mousePressed(int b) const { return inRange(b, kMaxButtons) && m_buttons[b] && !m_prevButtons[b]; }
bool Input::mouseReleased(int b) const { return inRange(b, kMaxButtons) && !m_buttons[b] && m_prevButtons[b]; }

void Input::beginFrame() {
    m_prevKeys = m_keys;
    m_prevButtons = m_buttons;
    m_mouseDelta = glm::vec2(0.0f);
    m_scroll = 0.0f;
}

void Input::onKey(int key, int action) {
    if (!inRange(key, kMaxKeys) || action == GLFW_REPEAT) return;
    m_keys[key] = action == GLFW_PRESS;
}

void Input::onMouseButton(int button, int action) {
    if (!inRange(button, kMaxButtons)) return;
    m_buttons[button] = action == GLFW_PRESS;
}

void Input::onMouseMove(double x, double y) {
    glm::vec2 pos(static_cast<float>(x), static_cast<float>(y));
    if (m_hasMousePos) m_mouseDelta += pos - m_mousePos;
    m_mousePos = pos;
    m_hasMousePos = true;
}

void Input::onScroll(double dy) { m_scroll += static_cast<float>(dy); }

} // namespace voxel
