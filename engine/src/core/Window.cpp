#include "voxel/core/Window.h"
#include "voxel/core/Log.h"
#include <cstdlib>
#include <string>
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <stdexcept>

namespace voxel {

static int s_windowCount = 0;

static Input& inputFrom(GLFWwindow* w) {
    return static_cast<Window*>(glfwGetWindowUserPointer(w))->input();
}

Window::Window(const WindowConfig& config) : m_vsync(config.vsync) {
    if (s_windowCount == 0) {
        glfwSetErrorCallback([](int code, const char* desc) { log::error("GLFW ", code, ": ", desc); });
        // VOXEL_PLATFORM=x11|wayland picks the GLFW backend (default: GLFW's choice, Wayland on a
        // Wayland session).
        if (const char* p = std::getenv("VOXEL_PLATFORM")) {
            const std::string v = p;
            if (v == "x11") glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
            if (v == "wayland") glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WAYLAND);
        }
        if (!glfwInit()) throw std::runtime_error("glfwInit failed");
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#ifdef VOXEL_DEBUG
    glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GLFW_TRUE);
#endif
    glfwWindowHint(GLFW_SRGB_CAPABLE, GLFW_TRUE);
    // VOXEL_BACKGROUND=1: test and profiling runs. The window is never shown and never takes the
    // focus, so it doesn't pop up over what you're doing. Rendering and screenshots still work
    // (they read the back buffer). VOXEL_BACKGROUND=2: shown, but not focused or raised.
    if (const char* b = std::getenv("VOXEL_BACKGROUND"); b && *b && *b != '0') {
        glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
        if (std::string(b) != "2") glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    }

    m_window = glfwCreateWindow(config.width, config.height, config.title.c_str(), nullptr, nullptr);
    if (!m_window) {
        if (s_windowCount == 0) glfwTerminate();
        throw std::runtime_error("Failed to create window. Does your GPU/driver support OpenGL 4.6?");
    }
    ++s_windowCount;

    glfwMakeContextCurrent(m_window);
    if (!gladLoadGL(glfwGetProcAddress)) throw std::runtime_error("Failed to load OpenGL functions");
    setVSync(m_vsync);

    glfwSetWindowUserPointer(m_window, this);
    {
        const int p = glfwGetPlatform();
        log::info("GLFW platform: ", p == GLFW_PLATFORM_WAYLAND ? "Wayland" : p == GLFW_PLATFORM_X11 ? "X11" : "other");
    }
    // Installed before ImGui so its backend chains to these callbacks.
    glfwSetKeyCallback(m_window, [](GLFWwindow* w, int key, int, int action, int) { inputFrom(w).onKey(key, action); });
    glfwSetMouseButtonCallback(m_window, [](GLFWwindow* w, int b, int action, int) { inputFrom(w).onMouseButton(b, action); });
    glfwSetCursorPosCallback(m_window, [](GLFWwindow* w, double x, double y) { inputFrom(w).onMouseMove(x, y); });
    glfwSetScrollCallback(m_window, [](GLFWwindow* w, double, double dy) { inputFrom(w).onScroll(dy); });

    if (glfwRawMouseMotionSupported()) glfwSetInputMode(m_window, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
}

Window::~Window() {
    if (m_window) {
        glfwDestroyWindow(m_window);
        if (--s_windowCount == 0) glfwTerminate();
    }
}

void Window::pollEvents() {
    m_input.beginFrame();
    glfwPollEvents();
}

void Window::swapBuffers() { glfwSwapBuffers(m_window); }
bool Window::shouldClose() const { return glfwWindowShouldClose(m_window); }
void Window::requestClose() { glfwSetWindowShouldClose(m_window, GLFW_TRUE); }

void Window::setVSync(bool enabled) {
    m_vsync = enabled;
    glfwSwapInterval(enabled ? 1 : 0);
}

void Window::setCursorCaptured(bool captured) {
    if (captured == m_cursorCaptured) return;
    m_cursorCaptured = captured;
    glfwSetInputMode(m_window, GLFW_CURSOR, captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
}

void Window::setTitle(const std::string& title) { glfwSetWindowTitle(m_window, title.c_str()); }

glm::ivec2 Window::framebufferSize() const {
    glm::ivec2 size;
    glfwGetFramebufferSize(m_window, &size.x, &size.y);
    return size;
}

glm::ivec2 Window::windowSize() const {
    glm::ivec2 size;
    glfwGetWindowSize(m_window, &size.x, &size.y);
    return size;
}

float Window::aspectRatio() const {
    auto s = framebufferSize();
    return s.y > 0 ? static_cast<float>(s.x) / static_cast<float>(s.y) : 1.0f;
}

} // namespace voxel
