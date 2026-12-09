#pragma once
#include <string>
#include <glm/vec2.hpp>
#include "voxel/core/Input.h"

struct GLFWwindow;

namespace voxel {

struct WindowConfig {
    std::string title = "Voxel Engine";
    int width = 1600;
    int height = 900;
    bool vsync = true;
};

class Window {
public:
    explicit Window(const WindowConfig& config);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    void pollEvents();
    void swapBuffers();
    bool shouldClose() const;
    void requestClose();

    void setVSync(bool enabled);
    bool vsync() const { return m_vsync; }

    // Hides and locks the cursor for mouse-look.
    void setCursorCaptured(bool captured);
    bool cursorCaptured() const { return m_cursorCaptured; }

    void setTitle(const std::string& title);

    glm::ivec2 framebufferSize() const;
    glm::ivec2 windowSize() const; // in screen coordinates, matches mouse positions
    float aspectRatio() const;

    Input& input() { return m_input; }
    const Input& input() const { return m_input; }
    GLFWwindow* handle() const { return m_window; }

private:
    GLFWwindow* m_window = nullptr;
    Input m_input;
    bool m_vsync = true;
    bool m_cursorCaptured = false;
};

} // namespace voxel
