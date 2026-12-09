#pragma once

struct GLFWwindow;

namespace voxel {

class ImGuiLayer {
public:
    explicit ImGuiLayer(GLFWwindow* window);
    ~ImGuiLayer();
    ImGuiLayer(const ImGuiLayer&) = delete;
    ImGuiLayer& operator=(const ImGuiLayer&) = delete;

    void beginFrame();
    void endFrame();

    // True when ImGui is using the mouse/keyboard (e.g. hovering a panel),
    // so gameplay and camera input should be ignored.
    static bool wantsMouse();
    static bool wantsKeyboard();
};

} // namespace voxel
