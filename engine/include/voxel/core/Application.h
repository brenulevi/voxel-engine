#pragma once
#include <memory>
#include <string>
#include "voxel/core/Window.h"

namespace voxel {

class ImGuiLayer;

struct ApplicationConfig {
    WindowConfig window;
    std::string assetRoot = "assets";  // the game/sandbox owns its assets
    std::string engineAssetRoot = VOXEL_ENGINE_ASSET_DIR; // engine shaders etc.
    double fixedTimestep = 1.0 / 60.0; // physics/gameplay tick
    int maxFixedStepsPerFrame = 8;     // avoids the "spiral of death"
};

// Base class for the sandbox and the game. Override the hooks you need.
class Application {
public:
    explicit Application(const ApplicationConfig& config);
    virtual ~Application();

    void run();
    void quit();

protected:
    virtual void onInit() {}
    virtual void onShutdown() {}
    virtual void onFixedUpdate(double /*dt*/) {}  // fixed rate, deterministic-friendly
    virtual void onUpdate(double /*dt*/) {}       // once per frame, variable dt
    virtual void onRender(double /*alpha*/) {}    // alpha = interpolation factor between fixed steps
    virtual void onImGui() {}
    virtual void onFrameEnd() {}                 // after ImGui is drawn, before the swap (screenshots with the UI)

    Window& window() { return *m_window; }
    Input& input() { return m_window->input(); }
    const ApplicationConfig& config() const { return m_config; }
    std::string assetPath(const std::string& relative) const;
    std::string engineAssetPath(const std::string& relative) const;

    double time() const { return m_time; }
    double frameTime() const { return m_frameTime; }
    // CPU time of the last frame's ImGui (build + draw submission) and of SwapBuffers, in ms.
    float imguiMs() const { return m_imguiMs; }
    float swapMs() const { return m_swapMs; }

private:
    ApplicationConfig m_config;
    std::unique_ptr<Window> m_window;
    std::unique_ptr<ImGuiLayer> m_imgui;
    double m_time = 0.0;
    double m_frameTime = 0.0;
    float m_imguiMs = 0.0f;
    float m_swapMs = 0.0f;
};

} // namespace voxel
