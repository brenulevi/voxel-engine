#include "SandboxApp.h"
#include "voxel/core/Log.h"
#include "voxel/debug/ImGuiLayer.h"
#include "voxel/io/VoxFile.h"
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>

namespace {

// Palette indices used by the procedural building.
enum : uint8_t { Concrete = 1, Brick, Wood, Glass, Roof, Trim, CrateWood, CrateDark, Steel, SteelDark, Lamp };

voxel::Palette buildingPalette() {
    using voxel::Material;
    voxel::Palette p = voxel::Palette::defaultPalette();
    p.set(Concrete,  {150, 150, 145, 255}, Material::Concrete);
    p.set(Brick,     {150, 70, 55, 255},   Material::Brick);
    p.set(Wood,      {125, 90, 60, 255},   Material::Wood);
    p.set(Glass,     {130, 170, 200, 255}, Material::Glass);
    p.set(Roof,      {70, 70, 80, 255},    Material::Metal);
    p.set(Trim,      {220, 215, 200, 255}, Material::Wood);
    p.set(CrateWood, {170, 125, 70, 255},  Material::Wood);
    p.set(CrateDark, {110, 75, 40, 255},   Material::Wood);
    p.set(Steel,     {120, 130, 140, 255}, Material::Metal);
    p.set(SteelDark, {70, 78, 88, 255},    Material::Metal);
    p.set(Lamp,      {255, 210, 140, 255}, Material::Light);
    return p;
}

// A steel shipping-container-like box with ribbed walls, to show that metal resists blasts.
voxel::VoxelObject makeContainer() {
    const glm::ivec3 d(60, 26, 24);
    voxel::VoxelObject c(d, 0.1f);
    c.name = "steel container";
    c.setPalette(buildingPalette());
    c.fillBox({0, 0, 0}, d, Steel);
    c.fillBox({1, 1, 1}, d - 1, 0); // hollow, 1 voxel walls
    for (int x = 2; x < d.x - 2; x += 4) {
        c.fillBox({x, 1, 0}, {x + 1, d.y - 1, 1}, SteelDark);
        c.fillBox({x, 1, d.z - 1}, {x + 1, d.y - 1, d.z}, SteelDark);
    }
    return c;
}

// A two-story house, 10 cm voxels: brick walls with windows, concrete floors, a door, a flat roof.
voxel::VoxelObject makeHouse() {
    const glm::ivec3 d(100, 66, 80); // 10 x 6.6 x 8 m
    voxel::VoxelObject h(d, 0.1f);
    h.name = "house (procedural)";
    h.setPalette(buildingPalette());

    const int wall = 3, floorH = 3, storyH = 30;
    h.fillBox({0, 0, 0}, {d.x, floorH, d.z}, Concrete);                          // foundation
    for (int story = 0; story < 2; ++story) {
        int y0 = floorH + story * storyH, y1 = y0 + storyH;
        h.fillBox({0, y0, 0}, {d.x, y1, wall}, Brick);                          // walls
        h.fillBox({0, y0, d.z - wall}, {d.x, y1, d.z}, Brick);
        h.fillBox({0, y0, 0}, {wall, y1, d.z}, Brick);
        h.fillBox({d.x - wall, y0, 0}, {d.x, y1, d.z}, Brick);
        h.fillBox({0, y1 - floorH, 0}, {d.x, y1, d.z}, Concrete);               // ceiling / next floor
        h.fillBox({wall, y0, wall}, {d.x - wall, y0 + 1, d.z - wall}, Wood);     // floorboards

        // Windows on the long walls, with glass and trim.
        for (int x = 10; x + 14 < d.x; x += 22) {
            if (story == 0 && x > 40 && x < 60) continue; // leave room for the door
            for (int z : {0, d.z - wall}) {
                h.fillBox({x - 1, y0 + 9, z}, {x + 15, y0 + 23, z + wall}, Trim);
                h.fillBox({x, y0 + 10, z}, {x + 14, y0 + 22, z + wall}, 0);
                h.fillBox({x, y0 + 10, z + 1}, {x + 14, y0 + 22, z + 2}, Glass);
            }
        }
        // Windows on the short walls.
        for (int x : {0, d.x - wall}) {
            h.fillBox({x, y0 + 9, 31}, {x + wall, y0 + 23, 49}, Trim);
            h.fillBox({x, y0 + 10, 32}, {x + wall, y0 + 22, 48}, 0);
            h.fillBox({x + 1, y0 + 10, 32}, {x + 2, y0 + 22, 48}, Glass);
        }
    }
    h.fillBox({44, floorH + 1, 0}, {56, floorH + 22, wall}, 0);                  // front door opening
    h.fillBox({48, floorH + 24, 0}, {52, floorH + 26, 1}, Lamp);                 // lamp over the door
    h.fillBox({48, floorH + 24, d.z - 1}, {52, floorH + 26, d.z}, Lamp);
    for (int y : {storyH - 2, 2 * storyH})                                       // ceiling lamps inside
        h.fillBox({45, y, 36}, {55, y + 2, 44}, Lamp);
    h.fillBox({0, d.y - 3, 0}, {d.x, d.y, d.z}, Roof);                           // roof slab
    h.fillBox({0, d.y - 6, 0}, {d.x, d.y - 3, 2}, Trim);                         // roof edge
    h.fillBox({0, d.y - 6, d.z - 2}, {d.x, d.y - 3, d.z}, Trim);
    return h;
}

voxel::VoxelObject makeCrate(int size) {
    voxel::VoxelObject c(glm::ivec3(size), 0.1f);
    c.name = "crate";
    c.setPalette(buildingPalette());
    c.fillBox(glm::ivec3(0), glm::ivec3(size), CrateWood);
    // Dark frame along the edges.
    for (int a = 0; a < 3; ++a)
        for (int i : {0, size - 2})
            for (int j : {0, size - 2}) {
                glm::ivec3 mn(0), mx(size);
                mn[(a + 1) % 3] = i; mx[(a + 1) % 3] = i + 2;
                mn[(a + 2) % 3] = j; mx[(a + 2) % 3] = j + 2;
                c.fillBox(mn, mx, CrateDark);
            }
    return c;
}

} // namespace

void SandboxApp::onInit() {
    m_voxelRenderer = std::make_unique<voxel::VoxelRenderer>(engineAssetPath("shaders"));
    m_scene = std::make_unique<voxel::Scene>();

    m_camera.position = {-6.0f, 5.0f, 14.0f};
    m_camera.yaw = glm::radians(-25.0f);
    m_camera.pitch = glm::radians(-12.0f);
    m_camera.farPlane = 20000.0f; // see across big terrain maps (depth is reversed Z, so this is cheap)

    // Terrain map, flat around the origin so the test scene stands on level ground.
    m_noiseParams.flatRadius = 25.0f;
    std::snprintf(m_mapPath, sizeof(m_mapPath), "%s", assetPath("maps/test.terrain").c_str());
    buildScene(); // on the flat test ground until the map is ready
    newMap();
}

void SandboxApp::newMap() {
    if (m_mapJob.valid()) return;
    m_mapProgress = 0.0f;
    m_mapJobName = "Generating " + std::to_string(m_mapSize) + " m map";
    m_mapJobStart = std::chrono::steady_clock::now();
    const glm::vec2 size{float(m_mapSize)};
    const float cell = m_mapCell;
    const voxel::TerrainNoiseParams params = m_noiseParams;
    m_mapJob = std::async(std::launch::async, [this, size, cell, params]() -> std::optional<voxel::TerrainMap> {
        voxel::TerrainMap map(size, cell);
        map.generate(params, &m_mapProgress);
        return map;
    });
}

void SandboxApp::loadMap(const std::string& path) {
    if (m_mapJob.valid()) return;
    m_mapProgress = 0.0f;
    m_mapJobName = "Loading " + path;
    m_mapJobStart = std::chrono::steady_clock::now();
    m_mapJob = std::async(std::launch::async, [this, path] { return voxel::TerrainMap::load(path, &m_mapProgress); });
}

void SandboxApp::pollMapJob() {
    using namespace std::chrono_literals;
    if (!m_mapJob.valid() || m_mapJob.wait_for(0s) != std::future_status::ready) return;
    auto result = m_mapJob.get();
    const int ms = int(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - m_mapJobStart).count());
    if (!result) {
        m_mapStatus = m_mapJobName + " failed (see log)";
        return;
    }
    m_map = std::make_shared<voxel::TerrainMap>(std::move(*result));
    m_noiseParams = m_map->noise();
    m_mapStatus = m_mapJobName + ": done in " + std::to_string(ms) + " ms";
    createTerrain();
    buildScene();
}

void SandboxApp::createTerrain() {
    m_terrain.reset();
    if (m_useTerrain && m_map) m_terrain = std::make_unique<voxel::Terrain>(m_map, m_terrainSettings);
    m_voxelRenderer->setTerrain(m_terrain.get());
    m_renderSettings.drawGround = !m_terrain;     // the terrain is the ground now
    m_scene->physics().setGroundPlane(!m_terrain);
}

void SandboxApp::onShutdown() {
    if (m_mapJob.valid()) m_mapJob.wait();
    m_terrain.reset(); // waits for background generation
    m_scene.reset(); // free GPU volumes and bodies while the context is alive
    m_voxelRenderer.reset();
}

void SandboxApp::buildScene() {
    m_scene->clear();
    if (m_terrain) m_terrain->reset(); // its tiles were just removed with everything else
    m_selected = nullptr;
    m_lights.clear();

    auto house = makeHouse();
    house.position = {0.0f, house.worldSize().y * 0.5f, 0.0f};
    m_scene->add(std::move(house), voxel::BodyType::Static);

    // A small pyramid of crates to knock over.
    int n = 0;
    for (int row = 0; row < 4; ++row)
        for (int i = 0; i < 4 - row; ++i) {
            auto crate = makeCrate(10);
            crate.name = "crate " + std::to_string(++n);
            crate.position = {7.0f + i * 1.05f + row * 0.52f, 0.5f + row * 1.0f, 3.0f};
            m_scene->add(std::move(crate), voxel::BodyType::Dynamic);
        }
    auto tilted = makeCrate(14);
    tilted.name = "crate (dropped)";
    tilted.position = {8.0f, 6.0f, 7.0f};
    tilted.rotation = glm::quat(glm::radians(glm::vec3(20.0f, 30.0f, 10.0f)));
    m_scene->add(std::move(tilted), voxel::BodyType::Dynamic);

    auto container = makeContainer();
    container.position = {2.0f, container.worldSize().y * 0.5f, 9.0f};
    container.rotation = glm::angleAxis(glm::radians(10.0f), glm::vec3(0, 1, 0));
    m_scene->add(std::move(container), voxel::BodyType::Dynamic);

    // A solid glass block, to show refraction (flat window panes barely bend the view).
    voxel::VoxelObject block(glm::ivec3(15), 0.1f);
    block.name = "glass block";
    block.setPalette(buildingPalette());
    block.fillBox(glm::ivec3(0), glm::ivec3(15), Glass);
    block.position = {-2.5f, 0.75f, 8.5f};
    block.rotation = glm::angleAxis(glm::radians(35.0f), glm::vec3(0, 1, 0));
    m_scene->add(std::move(block), voxel::BodyType::Dynamic);

    loadVoxModels();
}

void SandboxApp::loadVoxModels() {
    namespace fs = std::filesystem;
    const fs::path dir = assetPath("models");
    if (!fs::exists(dir)) return;
    float x = -7.0f;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() != ".vox") continue;
        for (auto& obj : voxel::vox::load(entry.path().string())) {
            // Stand loaded models on the ground in a row left of the house.
            x -= obj.worldSize().x * 0.5f;
            obj.position += glm::vec3(x, obj.worldSize().y * 0.5f, 0.0f);
            x -= obj.worldSize().x * 0.5f + 1.0f;
            m_scene->add(std::move(obj), voxel::BodyType::Static);
        }
    }
}

void SandboxApp::reloadShaders() {
    m_voxelRenderer->reloadShaders();
    voxel::log::info("Shaders reloaded");
}

std::pair<glm::vec3, glm::vec3> SandboxApp::mouseRay() const {
    // While mouse-looking, aim from the screen center (crosshair); otherwise from the cursor.
    glm::vec2 ndc(0.0f);
    auto& self = const_cast<SandboxApp&>(*this);
    if (!self.window().cursorCaptured()) {
        glm::vec2 size = glm::vec2(self.window().windowSize());
        glm::vec2 m = self.input().mousePosition();
        ndc = {2.0f * m.x / size.x - 1.0f, 1.0f - 2.0f * m.y / size.y};
    }
    glm::mat4 invVP = glm::inverse(m_camera.projection(self.window().aspectRatio()) * m_camera.view());
    glm::vec4 nearP = invVP * glm::vec4(ndc, 1.0f, 1.0f); // reversed Z: 1 is the near plane
    glm::vec4 farP = invVP * glm::vec4(ndc, 0.0f, 1.0f);
    glm::vec3 a = glm::vec3(nearP) / nearP.w, b = glm::vec3(farP) / farP.w;
    return {m_camera.position, glm::normalize(b - a)};
}

void SandboxApp::explodeAtCursor() {
    auto [origin, dir] = mouseRay();
    auto hit = m_scene->raycast(origin, dir, 500.0f);
    if (!hit) return;
    m_selected = nullptr; // the hit object may split or vanish
    m_lastCarved = m_scene->explode(hit->hit.worldPos, m_carveRadius, m_blastStrength);
}

void SandboxApp::throwCrate() {
    auto [origin, dir] = mouseRay();
    auto crate = makeCrate(6);
    crate.name = "thrown crate";
    crate.position = origin + dir * 1.0f;
    crate.rotation = glm::quatLookAt(dir, glm::vec3(0, 1, 0));
    m_scene->add(std::move(crate), voxel::BodyType::Dynamic, dir * m_throwSpeed);
}

void SandboxApp::placeLightAtCursor() {
    auto [origin, dir] = mouseRay();
    auto hit = m_scene->raycast(origin, dir, 200.0f);
    if (!hit) return;
    glm::vec3 n = hit->object->rotation * glm::vec3(hit->hit.normal);
    voxel::PointLight light = m_newLight;
    light.position = hit->hit.worldPos + n * 0.5f;
    m_lights.push_back(light);
}

// Stress test for clustered lighting: small colored lights without shadows around the origin.
void SandboxApp::scatterLights(int count) {
    uint32_t seed = 777u + uint32_t(m_lights.size());
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
    for (int i = 0; i < count; ++i) {
        voxel::PointLight l;
        l.position = {rnd() * 60.0f - 30.0f, 0.3f + rnd() * 2.0f, rnd() * 60.0f - 30.0f};
        l.color = glm::normalize(glm::vec3(rnd(), rnd(), rnd()) + 0.1f);
        l.intensity = 2.0f + rnd() * 4.0f;
        l.range = 4.0f + rnd() * 3.0f;
        l.castShadows = false;
        m_lights.push_back(l);
    }
}

void SandboxApp::setNight(bool night) {
    if (night == m_night) return;
    if (night) {
        m_dayColors = m_renderSettings;
        m_renderSettings.sunColor = {0.04f, 0.05f, 0.08f}; // moonlight
        m_renderSettings.skyColor = {0.004f, 0.007f, 0.02f};
        m_renderSettings.horizonColor = {0.012f, 0.016f, 0.03f};
        m_renderSettings.groundBounceColor = {0.003f, 0.003f, 0.004f};
    } else {
        m_renderSettings.sunColor = m_dayColors.sunColor;
        m_renderSettings.skyColor = m_dayColors.skyColor;
        m_renderSettings.horizonColor = m_dayColors.horizonColor;
        m_renderSettings.groundBounceColor = m_dayColors.groundBounceColor;
    }
    m_night = night;
}

// Terrain brush: while a brush is selected, holding the left mouse button edits the map under the cursor.
void SandboxApp::updateBrush(float dt) {
    auto& in = input();
    const bool uiHasMouse = voxel::ImGuiLayer::wantsMouse() && !window().cursorCaptured();
    auto [origin, dir] = mouseRay();
    m_brushHit = uiHasMouse ? std::nullopt : m_map->raycast(origin, dir, 1000.0f);
    if (!m_brushHit) return;
    if (in.mousePressed(GLFW_MOUSE_BUTTON_LEFT)) m_flattenHeight = m_brushHit->y; // flatten to where you clicked
    if (!in.mouseDown(GLFW_MOUSE_BUTTON_LEFT)) return;
    static const voxel::TerrainMap::Brush kBrushes[] = {voxel::TerrainMap::Brush::Raise, voxel::TerrainMap::Brush::Raise,
                                                        voxel::TerrainMap::Brush::Lower, voxel::TerrainMap::Brush::Smooth,
                                                        voxel::TerrainMap::Brush::Flatten, voxel::TerrainMap::Brush::Paint};
    voxel::TerrainMap::BrushStroke stroke;
    stroke.brush = kBrushes[m_brushMode];
    stroke.center = {m_brushHit->x, m_brushHit->z};
    stroke.radius = m_brushRadius;
    stroke.strength = m_brushStrength;
    stroke.targetHeight = m_flattenHeight;
    stroke.paint = voxel::TerrainPaint(m_brushPaint);
    m_map->applyBrush(stroke, dt);
}

void SandboxApp::terrainEditorUI() {
    ImGui::SeparatorText("Terrain map");
    if (ImGui::Checkbox("Use terrain map", &m_useTerrain)) {
        createTerrain();
        buildScene();
    }
    if (m_mapJob.valid()) {
        ImGui::ProgressBar(m_mapProgress.load(), ImVec2(-1, 0), m_mapJobName.c_str());
    }
    if (!m_map) return;
    const glm::vec2 size = m_map->size();
    ImGui::Text("Map %.0f x %.0f m, %d x %d samples (%.1f m apart)", size.x, size.y, m_map->samples().x,
                m_map->samples().y, m_map->cellSize());
    if (m_terrain) {
        const auto& ts = m_terrain->stats();
        ImGui::Text("Voxel tiles: %d (+%d generating)   Damaged: %d", ts.loadedTiles, ts.generatingTiles, ts.editedTiles);
        ImGui::Text("Far tiles: %d (+%d generating, %d drawn)   Map memory: %.0f MB", ts.lodTiles, ts.lodGenerating,
                    m_voxelRenderer->stats().terrainLodDrawn,
                    double(voxel::TerrainMap::memoryFor(m_map->size(), m_map->cellSize())) / 1048576.0);
        ImGui::Text("Last tile added in %.2f ms", ts.lastAddMs);
    }

    // Files.
    ImGui::InputText("File", m_mapPath, sizeof(m_mapPath));
    if (ImGui::Button("Save")) {
        std::filesystem::create_directories(std::filesystem::path(m_mapPath).parent_path());
        m_mapStatus = m_map->save(m_mapPath) ? std::string("Saved ") + m_mapPath : "Save failed (see log)";
    }
    ImGui::SameLine();
    if (ImGui::Button("Load")) loadMap(m_mapPath);
    if (!m_mapStatus.empty()) ImGui::TextDisabled("%s", m_mapStatus.c_str());

    // Brush.
    ImGui::Combo("Brush", &m_brushMode, "Off (click blasts)\0Raise\0Lower\0Smooth\0Flatten\0Paint\0");
    if (m_brushMode != 0) {
        ImGui::SliderFloat("Brush radius (m)", &m_brushRadius, 0.5f, 40.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat(m_brushMode <= 2 ? "Brush strength (m/s)" : "Brush strength", &m_brushStrength, 0.1f, 20.0f,
                           "%.1f", ImGuiSliderFlags_Logarithmic);
        if (m_brushMode == 5) {
            const char* names[int(voxel::TerrainPaint::Count)];
            for (int i = 0; i < int(voxel::TerrainPaint::Count); ++i) names[i] = voxel::terrainPaintName(voxel::TerrainPaint(i));
            ImGui::Combo("Paint", &m_brushPaint, names, int(voxel::TerrainPaint::Count));
        }
        ImGui::TextDisabled("Hold left mouse on the ground. Flatten levels to where you clicked.");
    }

    // New map from noise.
    if (ImGui::CollapsingHeader("New map from noise")) {
        static const int kSizes[] = {256, 512, 1024, 2048, 4096, 8192};
        int sizeIdx = 0;
        while (sizeIdx < 5 && kSizes[sizeIdx] < m_mapSize) ++sizeIdx;
        if (ImGui::Combo("Map size (m)", &sizeIdx, "256\0" "512\0" "1024\0" "2048\0" "4096\0" "8192\0")) {
            m_mapSize = kSizes[sizeIdx];
            m_mapCell = m_mapSize <= 512 ? 0.4f : m_mapSize <= 2048 ? 0.5f : 1.0f;
        }
        ImGui::SliderFloat("Sample spacing (m)", &m_mapCell, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        ImGui::TextDisabled("Memory: %.0f MB", double(voxel::TerrainMap::memoryFor(glm::vec2(float(m_mapSize)), m_mapCell)) / 1048576.0);
        int seed = int(m_noiseParams.seed);
        if (ImGui::InputInt("Seed", &seed)) m_noiseParams.seed = uint32_t(seed);
        auto& n = m_noiseParams;
        ImGui::SliderFloat("Base height", &n.baseHeight, -20.0f, 40.0f);
        ImGui::SliderFloat("Continental height", &n.continentalHeight, 0.0f, 60.0f);
        ImGui::SliderFloat("Continental scale", &n.continentalScale, 100.0f, 3000.0f, "%.0f");
        ImGui::SliderFloat("Hill height", &n.hillHeight, 0.0f, 60.0f);
        ImGui::SliderFloat("Hill scale", &n.hillScale, 20.0f, 1000.0f, "%.0f");
        ImGui::SliderFloat("Bump height", &n.bumpHeight, 0.0f, 10.0f);
        ImGui::SliderFloat("Bump scale", &n.bumpScale, 5.0f, 200.0f, "%.0f");
        ImGui::SliderFloat("Mountain height", &n.mountainHeight, 0.0f, 300.0f);
        ImGui::SliderFloat("Mountain scale", &n.mountainScale, 50.0f, 2000.0f, "%.0f");
        ImGui::SliderFloat("Mountains start", &n.mountainStart, -1.0f, 1.0f);
        ImGui::SliderFloat("Mountains full", &n.mountainFull, -1.0f, 1.5f);
        ImGui::SliderFloat("Warp", &n.warp, 0.0f, 200.0f);
        ImGui::SliderFloat("Flat radius", &n.flatRadius, 0.0f, 200.0f);
        ImGui::SliderFloat("Detail height", &n.detailHeight, 0.0f, 2.0f);
        ImGui::SliderFloat("Detail scale", &n.detailScale, 1.0f, 30.0f);
        ImGui::BeginDisabled(m_mapJob.valid());
        if (ImGui::Button("Generate new map (replaces the current one)")) newMap();
        ImGui::EndDisabled();
    }
    if (ImGui::CollapsingHeader("Streaming")) {
        ImGui::SliderFloat("Voxel radius (m)", &m_terrainSettings.nearRadius, 10.0f, 120.0f, "%.0f");
        ImGui::SliderFloat("Far radius (m)", &m_terrainSettings.farRadius, 500.0f, 20000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("Far detail", &m_terrainSettings.lodDetail, 1.0f, 6.0f, "%.1f");
        if (ImGui::Button("Apply")) {
            createTerrain();
            buildScene();
        }
    }
}

void SandboxApp::onFixedUpdate(double dt) {
    if (!m_paused) m_scene->fixedUpdate(static_cast<float>(dt));
}

void SandboxApp::onUpdate(double dt) {
    auto& in = input();

    const bool uiHasMouse = voxel::ImGuiLayer::wantsMouse() && !window().cursorCaptured();
    bool looking = !uiHasMouse && m_cameraController.update(m_camera, in, static_cast<float>(dt));
    window().setCursorCaptured(looking);

    if (m_terrain && m_brushMode != 0) updateBrush(static_cast<float>(dt));
    else if (!uiHasMouse && in.mousePressed(GLFW_MOUSE_BUTTON_LEFT)) explodeAtCursor();

    m_hoverMaterial = nullptr;
    if (!uiHasMouse) {
        auto [origin, dir] = mouseRay();
        if (auto hit = m_scene->raycast(origin, dir, 200.0f))
            m_hoverMaterial = voxel::materialInfo(hit->object->materialAt(hit->hit.voxel)).name;
    }

    if (!voxel::ImGuiLayer::wantsKeyboard()) {
        if (in.keyPressed(GLFW_KEY_ESCAPE)) quit();
        if (in.keyPressed(GLFW_KEY_F1)) m_showDebug = !m_showDebug;
        if (in.keyPressed(GLFW_KEY_F5)) reloadShaders();
        if (in.keyPressed(GLFW_KEY_R) && !looking) buildScene();
        if (in.keyPressed(GLFW_KEY_F)) throwCrate();
        if (in.keyPressed(GLFW_KEY_P)) m_paused = !m_paused;
        if (in.keyPressed(GLFW_KEY_N)) setNight(!m_night);
        if (in.keyPressed(GLFW_KEY_L) && !uiHasMouse) placeLightAtCursor();
    }

    pollMapJob();
    if (m_terrain) m_terrain->update(*m_scene, m_camera.position);

    float fps = dt > 0.0 ? static_cast<float>(1.0 / dt) : 0.0f;
    m_fpsSmoothed = m_fpsSmoothed == 0.0f ? fps : m_fpsSmoothed * 0.95f + fps * 0.05f;
}

void SandboxApp::onRender(double alpha) {
    // The renderer clears and draws sky, ground, shadows and voxel objects.
    m_voxelRenderer->render(m_scene->objects(), m_lights, m_camera, window().aspectRatio(), m_renderSettings,
                            m_paused ? 1.0f : static_cast<float>(alpha));
}

void SandboxApp::onImGui() {
    // Crosshair while mouse-looking. ImGui draw calls must happen inside the ImGui frame (onImGui), not onRender.
    if (window().cursorCaptured()) {
        auto* dl = ImGui::GetBackgroundDrawList();
        ImVec2 c = ImGui::GetMainViewport()->GetCenter();
        dl->AddCircle(c, 3.0f, IM_COL32(255, 255, 255, 200), 12, 1.5f);
    }

    // Brush outline on the ground.
    if (m_terrain && m_brushMode != 0 && m_brushHit) {
        auto* dl = ImGui::GetBackgroundDrawList();
        const glm::mat4 vp = m_camera.projection(window().aspectRatio()) * m_camera.view();
        const glm::vec2 size = glm::vec2(window().windowSize());
        ImVec2 pts[64];
        int n = 0;
        for (int i = 0; i < 64; ++i) {
            float a = float(i) / 64.0f * 6.2831853f;
            glm::vec2 p = glm::vec2(m_brushHit->x, m_brushHit->z) + glm::vec2(std::cos(a), std::sin(a)) * m_brushRadius;
            glm::vec4 c = vp * glm::vec4(p.x, m_map->height(p.x, p.y) + 0.05f, p.y, 1.0f);
            if (c.w <= 0.0f) continue;
            glm::vec2 ndc = glm::vec2(c) / c.w;
            pts[n++] = ImVec2((ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y);
        }
        if (n > 2) dl->AddPolyline(pts, n, IM_COL32(255, 230, 120, 220), ImDrawFlags_Closed, 2.0f);
    }

    if (!m_showDebug) return;

    ImGui::SetNextWindowPos({10, 10}, ImGuiCond_FirstUseEver);
    ImGui::Begin("Debug (F1)", &m_showDebug, ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::Text("%.0f fps  (%.2f ms)", m_fpsSmoothed, 1000.0f / (m_fpsSmoothed > 0 ? m_fpsSmoothed : 1.0f));
    const auto& stats = m_voxelRenderer->stats();
    ImGui::Text("Objects drawn: %d   Uploaded: %.1f KB", stats.objectsDrawn, stats.bytesUploaded / 1024.0f);

    bool vsync = window().vsync();
    if (ImGui::Checkbox("VSync", &vsync)) window().setVSync(vsync);

    ImGui::SeparatorText("Camera");
    ImGui::Text("Pos: %.1f %.1f %.1f", m_camera.position.x, m_camera.position.y, m_camera.position.z);
    ImGui::SliderFloat("Speed", &m_cameraController.speed, 0.5f, 100.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    float fovDeg = glm::degrees(m_camera.fovY);
    if (ImGui::SliderFloat("FOV", &fovDeg, 30.0f, 110.0f)) m_camera.fovY = glm::radians(fovDeg);

    ImGui::SeparatorText("Rendering");
    if (ImGui::SliderFloat3("Sun dir", &m_renderSettings.sunDirection.x, -1.0f, 1.0f)) {
        if (glm::length(m_renderSettings.sunDirection) < 1e-3f) m_renderSettings.sunDirection = {0, 1, 0};
        m_renderSettings.sunDirection = glm::normalize(m_renderSettings.sunDirection);
    }
    ImGui::Checkbox("Shadows", &m_renderSettings.shadows);
    ImGui::SameLine();
    ImGui::Checkbox("Voxel AO", &m_renderSettings.ambientOcclusion);
    ImGui::SameLine();
    ImGui::Checkbox("Exact self shadows", &m_renderSettings.selfShadows);
    ImGui::SameLine();
    ImGui::Checkbox("Normals", &m_renderSettings.showNormals);
    ImGui::SliderFloat("Shadow distance (m)", &m_renderSettings.shadowDistance, 20.0f, 500.0f, "%.0f");
    ImGui::SliderFloat("Cascade split", &m_renderSettings.cascadeSplitLambda, 0.0f, 1.0f);
    ImGui::Checkbox("Show cascades", &m_renderSettings.showCascades);
    ImGui::Checkbox("SSAO", &m_renderSettings.ssao);
    ImGui::SameLine();
    ImGui::Checkbox("Show AO", &m_renderSettings.showAO);
    ImGui::SliderFloat("SSAO radius", &m_renderSettings.ssaoRadius, 0.1f, 3.0f, "%.2f m");
    ImGui::SliderFloat("SSAO strength", &m_renderSettings.ssaoStrength, 0.2f, 4.0f);
    static const int kSizes[] = {1024, 2048, 4096, 8192};
    int sizeIdx = 0;
    while (sizeIdx < 3 && kSizes[sizeIdx] < m_renderSettings.shadowMapSize) ++sizeIdx;
    if (ImGui::Combo("Shadow map (per cascade)", &sizeIdx, "1024\0" "2048\0" "4096\0" "8192\0")) m_renderSettings.shadowMapSize = kSizes[sizeIdx];
    ImGui::SliderFloat("Exposure", &m_renderSettings.exposure, 0.1f, 3.0f);
    ImGui::SliderFloat("Fog", &m_renderSettings.fogDensity, 0.0f, 0.01f, "%.5f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Fog height falloff", &m_renderSettings.fogHeightFalloff, 0.0f, 0.05f, "%.4f", ImGuiSliderFlags_Logarithmic);
    ImGui::ColorEdit3("Sun color", &m_renderSettings.sunColor.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
    ImGui::ColorEdit3("Sky color", &m_renderSettings.skyColor.x, ImGuiColorEditFlags_Float);

    ImGui::SeparatorText("Point lights");
    bool night = m_night;
    if (ImGui::Checkbox("Night (N)", &night)) setNight(night);
    ImGui::Text("Lights this frame: %d (%d with shadows)   Placed: %d", stats.lights, stats.shadowedLights,
                static_cast<int>(m_lights.size()));
    ImGui::Checkbox("Point lights", &m_renderSettings.pointLights);
    ImGui::SameLine();
    ImGui::Checkbox("Emissive voxels", &m_renderSettings.emissiveLights);
    ImGui::SameLine();
    ImGui::Checkbox("Point shadows", &m_renderSettings.pointShadows);
    ImGui::Checkbox("Clustered", &m_renderSettings.clusteredLights);
    ImGui::SameLine();
    ImGui::Checkbox("Glass tints light", &m_renderSettings.glassTint);
    ImGui::SameLine();
    ImGui::Checkbox("See-through glass", &m_renderSettings.seeThroughGlass);
    ImGui::SameLine();
    ImGui::Checkbox("Refraction", &m_renderSettings.glassRefraction);
    ImGui::SliderFloat("Emissive intensity", &m_renderSettings.emissiveIntensity, 0.0f, 10.0f);
    ImGui::SliderInt("Shadowed lights", &m_renderSettings.maxShadowedLights, 0, voxel::VoxelRenderer::kMaxShadowedLights);
    static const int kCube[] = {256, 512, 1024};
    int cubeIdx = 0;
    while (cubeIdx < 2 && kCube[cubeIdx] < m_renderSettings.pointShadowSize) ++cubeIdx;
    if (ImGui::Combo("Cube shadow size", &cubeIdx, "256\0" "512\0" "1024\0")) m_renderSettings.pointShadowSize = kCube[cubeIdx];
    ImGui::TextDisabled("L places a light at the cursor using these values:");
    ImGui::ColorEdit3("Light color", &m_newLight.color.x, ImGuiColorEditFlags_Float);
    ImGui::SliderFloat("Light intensity", &m_newLight.intensity, 0.5f, 100.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Light range (m)", &m_newLight.range, 1.0f, 40.0f, "%.1f");
    ImGui::Checkbox("Light casts shadows", &m_newLight.castShadows);
    if (ImGui::Button("Clear placed lights")) m_lights.clear();
    ImGui::SameLine();
    if (ImGui::Button("Scatter 200 lights")) scatterLights(200);

    if (ImGui::Button("Reload shaders (F5)")) reloadShaders();
    ImGui::SameLine();
    ImGui::Checkbox("ImGui demo", &m_showImGuiDemo);

    terrainEditorUI();

    ImGui::SeparatorText("Physics");
    const auto ps = m_scene->physics().stats();
    ImGui::Text("Bodies: %d (%d awake)   Step: %.2f ms", ps.bodies, ps.activeBodies, ps.lastStepMs);
    ImGui::Text("Last shape: %d chunks, %d boxes in %.2f ms", ps.lastShapeChunks, ps.lastShapeBoxes, ps.lastShapeBuildMs);
    ImGui::Checkbox("Paused (P)", &m_paused);
    ImGui::SameLine();
    if (ImGui::Button("Step") && m_paused) m_scene->fixedUpdate(float(config().fixedTimestep));
    ImGui::SliderFloat("Throw speed", &m_throwSpeed, 1.0f, 80.0f, "%.0f m/s");

    ImGui::SeparatorText("Destruction");
    ImGui::SliderFloat("Blast radius (m)", &m_carveRadius, 0.1f, 3.0f, "%.2f");
    ImGui::SliderFloat("Blast strength", &m_blastStrength, 0.1f, 3.0f, "%.2f");
    ImGui::TextDisabled("Strength vs hardness: wood 0.15, brick 0.4, concrete 0.5, metal 0.85");
    if (m_hoverMaterial) ImGui::Text("Under cursor: %s", m_hoverMaterial);
    else ImGui::TextUnformatted("Under cursor: -");
    ImGui::SliderFloat("Blast impulse", &m_scene->destruction.explosionImpulse, 0.0f, 30.0f, "%.1f");
    ImGui::SliderInt("Min debris voxels", &m_scene->destruction.minDebrisVoxels, 1, 200);
    const auto& ss = m_scene->stats();
    ImGui::Text("Last blast: %d voxels, %d pieces, %d dust (split %.2f ms)", m_lastCarved, ss.lastSplitPieces,
                ss.lastDustVoxels, ss.lastSplitMs);
    if (ImGui::Button("Rebuild scene (R)")) buildScene();

    ImGui::SeparatorText("Objects");
    const auto& objects = m_scene->objects();
    ImGui::Text("%zu objects", objects.size());
    bool selectedAlive = false;
    if (ImGui::BeginListBox("##objects", ImVec2(-FLT_MIN, 6 * ImGui::GetTextLineHeightWithSpacing()))) {
        for (size_t i = 0; i < objects.size(); ++i) {
            ImGui::PushID(int(i));
            if (ImGui::Selectable(objects[i]->name.c_str(), m_selected == objects[i].get())) m_selected = objects[i].get();
            if (m_selected == objects[i].get()) selectedAlive = true;
            ImGui::PopID();
        }
        ImGui::EndListBox();
    }
    if (!selectedAlive) m_selected = nullptr;
    if (m_selected) {
        auto& obj = *m_selected;
        glm::ivec3 d = obj.dims();
        ImGui::Text("Grid %d x %d x %d   (%.1f x %.1f x %.1f m)", d.x, d.y, d.z,
                    obj.worldSize().x, obj.worldSize().y, obj.worldSize().z);
        ImGui::Text("Solid voxels: %zu   %s", obj.solidCount(), obj.dynamic ? "dynamic" : "static");
        if (obj.dynamic && obj.physicsBody != voxel::kInvalidBody)
            ImGui::Text("Mass: %.1f kg", m_scene->physics().mass(obj.physicsBody));
        bool moved = ImGui::DragFloat3("Position", &obj.position.x, 0.05f);
        glm::vec3 euler = glm::degrees(glm::eulerAngles(obj.rotation));
        if (ImGui::DragFloat3("Rotation", &euler.x, 0.5f)) {
            obj.rotation = glm::quat(glm::radians(euler));
            moved = true;
        }
        if (moved && obj.physicsBody != voxel::kInvalidBody) {
            m_scene->physics().setTransform(obj.physicsBody, obj.position, obj.rotation);
            obj.prevPosition = obj.position;
            obj.prevRotation = obj.rotation;
        }
        if (ImGui::Button("Save as .vox")) {
            std::string file = obj.name.substr(0, obj.name.find_first_of(" .#"));
            std::filesystem::create_directories(assetPath("models"));
            if (voxel::vox::save(assetPath("models/" + file + ".vox"), obj))
                voxel::log::info("Saved models/", file, ".vox");
        }
    }

    ImGui::SeparatorText("Controls");
    ImGui::TextUnformatted("Hold RMB: look  |  WASD: move  |  Q/E: down/up\n"
                           "Shift: fast  |  Scroll (while looking): speed\n"
                           "LMB: blast (crosshair while looking)  |  F: throw crate\n"
                           "P: pause physics  |  R: rebuild scene  |  Esc: quit");
    ImGui::End();

    if (m_showImGuiDemo) ImGui::ShowDemoWindow(&m_showImGuiDemo);
}
