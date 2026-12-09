#pragma once
#include "voxel/core/Application.h"
#include "voxel/render/Camera.h"
#include "voxel/render/Shader.h"
#include "voxel/render/VoxelRenderer.h"
#include "voxel/world/Scene.h"
#include <glm/glm.hpp>
#include <memory>
#include <vector>

// Test bed for engine features. Not part of the engine or the game.
class SandboxApp : public voxel::Application {
public:
    using Application::Application;

protected:
    void onInit() override;
    void onShutdown() override;
    void onFixedUpdate(double dt) override;
    void onUpdate(double dt) override;
    void onRender(double alpha) override;
    void onImGui() override;

private:
    void buildScene();
    void loadVoxModels();
    void reloadShaders();
    void explodeAtCursor();
    void throwCrate();
    void placeLightAtCursor();
    void setNight(bool night);
    void scatterLights(int count);
    std::pair<glm::vec3, glm::vec3> mouseRay() const;

    voxel::Camera m_camera;
    voxel::FlyCameraController m_cameraController;


    std::unique_ptr<voxel::VoxelRenderer> m_voxelRenderer;
    voxel::VoxelRenderSettings m_renderSettings;
    std::vector<voxel::PointLight> m_lights; // placed with L, cleared on rebuild
    voxel::PointLight m_newLight;            // template for the next placed light
    bool m_night = false;
    voxel::VoxelRenderSettings m_dayColors; // colors restored when leaving night mode
    std::unique_ptr<voxel::Scene> m_scene;
    voxel::VoxelObject* m_selected = nullptr;
    bool m_paused = false;

    float m_carveRadius = 0.6f;
    float m_throwSpeed = 25.0f;
    float m_blastStrength = 1.0f;
    const char* m_hoverMaterial = nullptr;
    int m_lastCarved = 0;
    bool m_showDebug = true;
    bool m_showImGuiDemo = false;
    float m_fpsSmoothed = 0.0f;
};
