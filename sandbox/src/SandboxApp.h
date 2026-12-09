#pragma once
#include "voxel/core/Application.h"
#include "voxel/render/Camera.h"
#include "voxel/render/Shader.h"
#include "voxel/render/VoxelRenderer.h"
#include "voxel/world/Scene.h"
#include "voxel/world/Terrain.h"
#include <atomic>
#include <chrono>
#include <future>
#include <glm/glm.hpp>
#include <memory>
#include <optional>
#include <string>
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
    void createTerrain();
    void newMap();                        // starts generating m_mapSize on a worker thread
    void loadMap(const std::string& path); // starts loading on a worker thread
    void pollMapJob();                    // swaps the finished map in
    void updateBrush(float dt);
    void terrainEditorUI();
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
    // Terrain map (authored data, saved to .terrain files) and its streaming into the scene.
    std::shared_ptr<voxel::TerrainMap> m_map;
    std::unique_ptr<voxel::Terrain> m_terrain; // null when the flat test ground is used
    voxel::TerrainSettings m_terrainSettings;
    voxel::TerrainNoiseParams m_noiseParams;
    bool m_useTerrain = true;
    int m_mapSize = 8192;   // meters, for new maps
    float m_mapCell = 1.0f; // meters between height samples, for new maps
    // Generating or loading a big map takes seconds, so it runs in the background.
    std::future<std::optional<voxel::TerrainMap>> m_mapJob;
    std::atomic<float> m_mapProgress{0.0f};
    std::string m_mapJobName;
    std::chrono::steady_clock::time_point m_mapJobStart;
    char m_mapPath[256] = {};
    std::string m_mapStatus;

    // Terrain brush (dev tool). Mode 0 = off: left click blasts as usual.
    int m_brushMode = 0;
    float m_brushRadius = 6.0f;
    float m_brushStrength = 3.0f;
    int m_brushPaint = 1;
    float m_flattenHeight = 0.0f;
    std::optional<glm::vec3> m_brushHit;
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
