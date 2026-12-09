#pragma once
#include <array>
#include <glm/vec2.hpp>

namespace voxel {

// Polled input state. Window feeds it from GLFW callbacks; call beginFrame()
// once per frame before polling events so "pressed/released this frame" work.
class Input {
public:
    static constexpr int kMaxKeys = 512;
    static constexpr int kMaxButtons = 8;

    bool keyDown(int key) const;
    bool keyPressed(int key) const;   // went down this frame
    bool keyReleased(int key) const;  // went up this frame

    bool mouseDown(int button) const;
    bool mousePressed(int button) const;
    bool mouseReleased(int button) const;

    glm::vec2 mousePosition() const { return m_mousePos; }
    glm::vec2 mouseDelta() const { return m_mouseDelta; }
    float scrollDelta() const { return m_scroll; }

    // Called by Window.
    void beginFrame();
    void onKey(int key, int action);
    void onMouseButton(int button, int action);
    void onMouseMove(double x, double y);
    void onScroll(double dy);

private:
    std::array<bool, kMaxKeys> m_keys{};
    std::array<bool, kMaxKeys> m_prevKeys{};
    std::array<bool, kMaxButtons> m_buttons{};
    std::array<bool, kMaxButtons> m_prevButtons{};
    glm::vec2 m_mousePos{0.0f};
    glm::vec2 m_mouseDelta{0.0f};
    bool m_hasMousePos = false;
    float m_scroll = 0.0f;
};

} // namespace voxel
