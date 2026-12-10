#include "voxel/core/Application.h"
#include "voxel/core/Log.h"
#include "voxel/debug/ImGuiLayer.h"
#include "voxel/render/GLDebug.h"
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <algorithm>

namespace voxel {

Application::Application(const ApplicationConfig& config) : m_config(config) {
    m_window = std::make_unique<Window>(config.window);
    gl::logDriverInfo();
    gl::initDebugOutput();
    m_imgui = std::make_unique<ImGuiLayer>(m_window->handle());
}

Application::~Application() = default;

std::string Application::assetPath(const std::string& relative) const {
    return m_config.assetRoot + "/" + relative;
}

std::string Application::engineAssetPath(const std::string& relative) const {
    return m_config.engineAssetRoot + "/" + relative;
}

void Application::quit() { m_window->requestClose(); }

void Application::run() {
    onInit();

    const double dt = m_config.fixedTimestep;
    double accumulator = 0.0;
    double previous = glfwGetTime();

    double hitchLogged = 0.0;
    while (!m_window->shouldClose()) {
        const double tPoll = glfwGetTime();
        m_window->pollEvents();
        const double tPolled = glfwGetTime();

        const double now = glfwGetTime();
        m_frameTime = std::min(now - previous, 0.25); // clamp after hitches / breakpoints
        previous = now;
        accumulator += m_frameTime;

        int steps = 0;
        while (accumulator >= dt && steps < m_config.maxFixedStepsPerFrame) {
            onFixedUpdate(dt);
            m_time += dt;
            accumulator -= dt;
            ++steps;
        }
        if (steps == m_config.maxFixedStepsPerFrame) accumulator = 0.0; // drop time we can't catch up on

        const double tUpdate = glfwGetTime();
        onUpdate(m_frameTime);

        const double tRender = glfwGetTime();
        auto fb = m_window->framebufferSize();
        glViewport(0, 0, fb.x, fb.y);
        onRender(accumulator / dt);

        const double tImgui = glfwGetTime();
        m_imgui->beginFrame();
        onImGui();
        m_imgui->endFrame();
        onFrameEnd();
        const double tSwap = glfwGetTime();
        m_imguiMs = float((tSwap - tImgui) * 1000.0);

        m_window->swapBuffers();
        const double tEnd = glfwGetTime();
        m_swapMs = float((tEnd - tSwap) * 1000.0);
        // Hitch log: any frame over 100 ms says where the time went (at most twice a second).
        if (tEnd - tPoll > 0.1 && tEnd - hitchLogged > 0.5) {
            hitchLogged = tEnd;
            log::warn("HITCH frame=", int((tEnd - tPoll) * 1000.0), "ms events=", int((tPolled - tPoll) * 1000.0),
                      " fixed=", int((tUpdate - tPolled) * 1000.0), "(", steps, " steps) update=", int((tRender - tUpdate) * 1000.0),
                      " render=", int((tImgui - tRender) * 1000.0), " imgui=", int(m_imguiMs), " swap=", int(m_swapMs),
                      " cursor=", m_window->cursorCaptured() ? "captured" : "free");
        }
    }

    onShutdown();
}

} // namespace voxel
