#include "SandboxApp.h"
#include "voxel/core/Log.h"
#include "voxel/debug/ImGuiLayer.h"
#include "voxel/io/VoxFile.h"
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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
    m_cloudRenderer = std::make_unique<voxel::CloudRenderer>(engineAssetPath("shaders"));
    m_voxelRenderer->setClouds(m_cloudRenderer.get(), &m_cloudSettings);
    game::applyWeather(m_cloudSettings, m_weather); // the storm sits at the map center (the world origin)
    m_lightSprites = std::make_unique<voxel::LightSpriteRenderer>(engineAssetPath("shaders"));
    m_lensFlare = std::make_unique<voxel::LensFlareRenderer>(engineAssetPath("shaders"));
    m_lensFlareSettings = game::sunLensFlare();
    m_scene = std::make_unique<voxel::Scene>();
    m_scene->particles = &m_particles;
    m_voxelRenderer->setParticles(&m_particles);
    m_particles.floorHeight = [this](float x, float z) { return m_terrain && m_map ? game::Effects::floorAt(m_map.get(), x, z) : 0.0f; };

    m_camera.position = {-6.0f, 5.0f, 14.0f};
    m_camera.yaw = glm::radians(-25.0f);
    m_camera.pitch = glm::radians(-12.0f);
    m_camera.farPlane = 40000.0f; // see across big terrain maps (depth is reversed Z, so this is cheap)
    // A 20 km world: the sea at its border carries on past the edge, out to the horizon.
    m_terrainSettings.farRadius = 32000.0f;
    m_terrainSettings.beyondMap = 10000.0f;
    // Water costs: only the top 6 m of deep water are voxels, and far water (3.2 m voxels and up,
    // about a kilometer out) is drawn opaque.
    m_terrainSettings.maxWaterDepth = 6.0f;
    m_terrainSettings.opaqueWaterLevel = 5;

    // Terrain map, flat around the origin so the test scene stands on level ground.
    m_noiseParams.flatRadius = 25.0f;
    std::snprintf(m_mapPath, sizeof(m_mapPath), "%s", assetPath("maps/test.terrain").c_str());
    readProfileEnv();
    // Multiplayer blasts (everyone's, through the host) carve the loaded ground and are remembered
    // by the terrain for tiles that load later.
    m_multiplayer.applyBlast = [this](glm::vec3 at, float radius, float strength) {
        m_selected = nullptr; // the hit object may split or vanish
        m_lastCarved = blast(at, radius, strength);
        if (m_terrain) m_terrain->addCrater(at, radius, strength);
    };
    // Gun hits others made on airplanes here; bots' crashes blast like the player's.
    m_multiplayer.applyHit = [this](voxel::VoxelObject& target, glm::vec3 localPoint, float radius, float strength, bool quiet) {
        m_combat.applyHit(target, localPoint, radius, strength, quiet);
    };
    m_combat.onBotCrash = [this](glm::vec3 at, float radius, float strength) {
        m_effects.blast(m_particles, m_terrain ? m_map.get() : nullptr, at, radius);
        m_multiplayer.blast(at, radius, strength, true);
    };
    if (const char* v = std::getenv("BOTS")) m_combat.settings.bots = std::clamp(std::atoi(v), 0, 12);
    if (const char* v = std::getenv("BOT_SKILL")) m_combat.settings.botSkill = std::clamp(float(std::atof(v)), 0.0f, 1.0f);
    if (const char* v = std::getenv("BOT_PASSIVE")) m_combat.settings.botsPassive = std::atoi(v) != 0; // target drones
    if (const char* v = std::getenv("BOT_DISTANCE")) m_combat.settings.spawnDistance = std::max(100.0f, float(std::atof(v)));
    if (const char* v = std::getenv("PLANE_GUNNER")) m_autoGunner = (m_autoGunnerMode = std::atoi(v)) != 0;
    m_combat.settings.autoTarget = m_autoGunner; // the test pilot has no middle mouse button
    // The host checks every remote airplane's reported flight against what the trainer can do.
    m_multiplayer.flightLimits = game::FlightLimits::forAirplane(game::buildTrainerAirplane().spec);
    m_multiplayer.groundHeight = [this](float x, float z) { return groundHeight(x, z); };
    m_multiplayer.readEnv(); // NET_HOST=port / NET_JOIN=host:port
    buildScene(); // on the flat test ground until the map is ready
    // MAP_LOAD=path.terrain starts on a saved map instead of a new one; MAP_SIZE=meters sizes new ones.
    if (const char* v = std::getenv("MAP_SIZE")) {
        m_mapSize = std::max(256, std::atoi(v));
        m_mapCell = m_mapSize <= 512 ? 0.4f : m_mapSize <= 2048 ? 0.5f : m_mapSize <= 8192 ? 1.0f : 2.0f;
    }
    if (const char* v = std::getenv("MAP_BEYOND")) m_terrainSettings.beyondMap = float(std::atof(v)); // sea past the edge (m)
    if (const char* v = std::getenv("WAVE_HEIGHT")) m_renderSettings.waves.amplitude = float(std::atof(v)); // 0 = flat water
    if (const char* v = std::getenv("WAVE_FOAM")) m_renderSettings.waves.foam = float(std::atof(v));
    if (const char* v = std::getenv("WATER_MAX_DEPTH")) m_terrainSettings.maxWaterDepth = float(std::atof(v));
    if (const char* v = std::getenv("WATER_OPAQUE_LEVEL")) m_terrainSettings.opaqueWaterLevel = std::atoi(v);
    if (const char* v = std::getenv("MAP_LOAD")) loadMap(v);
    else newMap();
}

namespace {
// Where generated maps are cached: MAP_CACHE_DIR, else the build folder's cache/maps.
std::string mapCacheDir() {
    if (const char* v = std::getenv("MAP_CACHE_DIR"); v && *v) return v;
    return std::string(SANDBOX_CACHE_DIR) + "/maps";
}
} // namespace

void SandboxApp::newMap() {
    if (m_mapJob.valid()) return;
    m_mapProgress = 0.0f;
    m_mapJobName = "Generating " + std::to_string(m_mapSize) + " m map";
    m_mapJobStart = std::chrono::steady_clock::now();
    const glm::vec2 size{float(m_mapSize)};
    const float cell = m_mapCell;
    const game::TerrainNoiseParams params = m_noiseParams;
    // Generated once per settings, then loaded from the map cache (MAP_CACHE=0 turns it off).
    const char* cacheEnv = std::getenv("MAP_CACHE");
    const std::string cacheDir = cacheEnv && std::string(cacheEnv) == "0" ? std::string() : mapCacheDir();
    m_mapFromCache = false;
    m_mapJob = std::async(std::launch::async, [this, size, cell, params, cacheDir]() -> std::optional<voxel::TerrainMap> {
        bool cached = false;
        auto map = game::loadOrGenerateNaturalTerrain(size, cell, params, cacheDir, &m_mapProgress, &cached);
        m_mapFromCache = cached;
        return map;
    });
}

void SandboxApp::loadMap(const std::string& path) {
    if (m_mapJob.valid()) return;
    m_mapProgress = 0.0f;
    m_mapJobName = "Loading " + path;
    m_mapJobStart = std::chrono::steady_clock::now();
    m_mapJob = std::async(std::launch::async, [this, path] {
        auto map = voxel::TerrainMap::load(path, &m_mapProgress);
        if (map) game::applyNaturalStyle(*map); // the look and settings are the game's
        return map;
    });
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
    m_noiseParams = game::applyNaturalStyle(*m_map);
    m_mapStatus = m_mapJobName + ": done in " + std::to_string(ms) + " ms" + (m_mapFromCache ? " (from the cache)" : "");
    voxel::log::info("Map ready ", ms, " ms after the start of its job", m_mapFromCache ? " (from the cache)" : "");
    // An airfield near the start area: the flattest axis-aligned strip around, leveled and painted.
    m_runway = game::findRunwaySite(*m_map, {0.0f, 0.0f}, 900.0f, 24.0f, 70.0f);
    game::buildRunway(*m_map, *m_runway);
    m_runwayLights.build(*m_runway, [this](float x, float z) { return m_map->height(x, z); });
    voxel::log::info("Runway at (", m_runway->start.x, ", ", m_runway->start.y, "), ", m_runway->length, " m along ",
                     m_runway->alongX ? "X" : "Z", ", height ", m_runway->height);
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
    m_frameLog.reset();
    m_scene.reset(); // free GPU volumes and bodies while the context is alive
    m_voxelRenderer->setClouds(nullptr, nullptr);
    m_cloudRenderer.reset();
    m_lightSprites.reset();
    m_lensFlare.reset();
    m_voxelRenderer.reset();
}

void SandboxApp::buildScene() {
    m_scene->clear();
    m_multiplayer.sceneCleared(); // the remote airplanes went with it
    m_combat.sceneCleared();      // and the bots (they come back once the player is there)
    if (m_terrain) m_terrain->reset(); // its tiles were just removed with everything else
    if (m_terrain) // multiplayer: the world keeps every player's craters
        for (const auto& b : m_multiplayer.blasts()) m_terrain->addCrater(b.at, b.radius, b.strength);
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

    // The player: the airplane, on the runway when there is one, else on the flat test ground.
    m_plane = nullptr;
    m_airplane.reset();
    if (m_terrain && m_runway) spawnOnRunway();
    else spawnAirplane({0.0f, 1.62f, 40.0f + 20.0f * float(multiplayerSlot())}, glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0)), 0.0f, 0.0f);
}

float SandboxApp::groundHeight(float x, float z) const {
    return m_terrain && m_map ? m_map->height(x, z) : 0.0f;
}

void SandboxApp::spawnAirplane(glm::vec3 position, glm::quat rotation, float speed, float throttle) {
    if (m_plane && m_scene->contains(m_plane)) m_scene->remove(m_plane);
    game::AirplaneModel model = game::buildTrainerAirplane();
    model.object.position = position;
    model.object.rotation = rotation;
    m_airplane = std::make_unique<game::Airplane>(model.spec);
    m_plane = &m_scene->add(std::move(model.object), voxel::BodyType::Dynamic, rotation * glm::vec3(0, 0, -speed));
    m_airplane->attach(*m_scene, *m_plane);
    ++m_planeSerial;
    m_airplane->onCrash = [this](glm::vec3 at, float radius, float strength) {
        m_effects.blast(m_particles, m_terrain ? m_map.get() : nullptr, at, radius);
        m_multiplayer.blast(at, radius, strength, true); // the others get the crater too
        m_combat.playerCrashed();
    };
    m_navLights = [&] { auto n = game::NavLights::fromObject(*m_plane); n.navigation = m_navLights.navigation; n.strobes = m_navLights.strobes; return n; }();
    m_airplane->controls.throttle = throttle;
    voxel::log::info("Airplane spawned at (", position.x, ", ", position.y, ", ", position.z, ")");
    m_chaseInit = false;
    m_orbitYaw = m_orbitPitch = 0.0f;
    m_aimFrame = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); // (level)
    setAimDirection(rotation * glm::vec3(0, 0, -1));
    m_aimCam.init = false;
    m_aimPilot.reset();
    m_rawStick = {};
    if (!m_flyCamera && !m_profileCam) { // so the terrain streams in around it right away
        if (m_mouseAim) updateAimCamera(1.0f);
        else updateChaseCamera(1.0f);
    }
}

int SandboxApp::multiplayerSlot() const {
    const auto& net = m_multiplayer.session();
    return net.online() ? std::min<int>(net.localPeer(), 8) : 0;
}

void SandboxApp::spawnOnRunway() {
    if (!m_runway) return;
    const auto& r = *m_runway;
    const float sign = r.length < 0.0f ? -1.0f : 1.0f;
    const glm::vec2 dir = r.alongX ? glm::vec2(sign, 0.0f) : glm::vec2(0.0f, sign);
    // In multiplayer each player gets their own spot, 30 m apart down the runway.
    const glm::vec2 at = r.start + dir * (40.0f + 30.0f * float(multiplayerSlot()));
    // Grid center is 1.5 m above the tires; 10 cm more for the suspension to settle into.
    spawnAirplane({at.x, r.height + 1.62f, at.y}, glm::quatLookAt(glm::vec3(dir.x, 0.0f, dir.y), glm::vec3(0, 1, 0)), 0.0f, 0.0f);
}

void SandboxApp::spawnInAir() {
    // Level, ahead of the camera, at cruise speed and at least 150 m above the ground.
    glm::vec3 f = m_camera.forward();
    f.y = 0.0f;
    f = glm::length(f) > 1e-3f ? glm::normalize(f) : glm::vec3(0, 0, -1);
    glm::vec3 p = m_camera.position + f * 30.0f;
    p.y = std::max(p.y, groundHeight(p.x, p.z) + 150.0f);
    spawnAirplane(p, glm::quatLookAt(f, glm::vec3(0, 1, 0)), 50.0f, 0.7f);
}

void SandboxApp::setFlyCamera(bool fly) {
    if (fly == m_flyCamera) return;
    m_flyCamera = fly;
    if (fly) {
        const glm::vec3 f = m_camera.forward();
        m_camera.yaw = std::atan2(-f.x, -f.z);
        m_camera.pitch = std::asin(std::clamp(f.y, -0.99f, 0.99f));
        m_camera.orientation.reset();
    } else {
        m_chaseInit = false;
    }
}

// Keys go to the game unless the panels are using them: with the cursor captured (playing) only a
// text field being typed in keeps them; with the cursor free, whatever ImGui wants.
bool SandboxApp::gameHasKeyboard() {
    if (window().cursorCaptured()) return !ImGui::GetIO().WantTextInput;
    return !voxel::ImGuiLayer::wantsKeyboard();
}

void SandboxApp::updateAirplaneControls(float dt) {
    if (!m_airplane || !m_plane) return;
    auto& c = m_airplane->controls;
    auto& in = input();
    const bool keys = !m_flyCamera && gameHasKeyboard();
    auto key = [&](int a, int b = -1) { return keys && (in.keyDown(a) || (b >= 0 && in.keyDown(b))) ? 1.0f : 0.0f; };
    // Stick and rudder come from flyPilot every fixed step (the instructor, or the keys eased in).
    m_keyStick.pitch = key(GLFW_KEY_S, GLFW_KEY_DOWN) - key(GLFW_KEY_W, GLFW_KEY_UP);
    m_keyStick.roll = key(GLFW_KEY_D, GLFW_KEY_RIGHT) - key(GLFW_KEY_A, GLFW_KEY_LEFT);
    m_keyStick.yaw = key(GLFW_KEY_E) - key(GLFW_KEY_Q);
    c.throttle = std::clamp(c.throttle + (key(GLFW_KEY_LEFT_SHIFT, GLFW_KEY_RIGHT_SHIFT) - key(GLFW_KEY_LEFT_CONTROL, GLFW_KEY_RIGHT_CONTROL)) * 0.6f * dt, 0.0f, 1.0f);
    c.brakes = key(GLFW_KEY_B, GLFW_KEY_SPACE) > 0.0f;
    if (keys && in.keyPressed(GLFW_KEY_F)) c.flaps = c.flaps < 0.25f ? 0.5f : c.flaps < 0.75f ? 1.0f : 0.0f;

    if (m_autopilot) {
        // Test pilot (PLANE_AUTO=1), through mouse aim: full power, aim level until 30 m/s, then
        // 12 degrees up until 150 m above the ground, then level in a slow right turn.
        const auto& t = m_airplane->telemetry();
        m_mouseAim = true;
        c.throttle = 1.0f;
        c.flaps = 0.0f;
        const glm::vec3 d = aimDirection();
        float yaw = std::atan2(-d.x, -d.z), pitch = 0.0f;
        auto aimAt = [&] { setAimDirection({-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)}); };
        if (m_holdAltitude > -1e5f && m_plane) {
            // Hold the PLANE_SPAWN height, straight on.
            const float err = m_holdAltitude - m_plane->position.y;
            pitch = std::clamp(err * 0.02f, -0.12f, 0.15f);
            aimAt();
            c.throttle = 0.75f;
            return;
        }
        if (t.wheelsOnGround > 0 && t.airspeed < 30.0f) pitch = 0.0f;
        else if (t.heightAboveGround < 150.0f) pitch = glm::radians(12.0f);
        else {
            pitch = glm::radians(2.0f);
            yaw -= 0.15f * dt;
        }
        aimAt();
    }
}

// Stick and rudder every fixed step. Mouse aim: the instructor flies the nose to the aim, and the keys
// fly the axis they hold (let go, the airplane goes back to the aim, which stays where the camera
// looks, as in War Thunder; a roll by hand leaves the bank held until the aim moves away). Keyboard
// flying: the assisted keys (MouseAimPilot::flyKeys), or the bare stick eased in and out.
void SandboxApp::flyPilot(float dt) {
    if (!m_airplane || !m_plane || m_plane->physicsBody == voxel::kInvalidBody) return;
    auto& c = m_airplane->controls;
    const MouseAimPilot::Manual keys{.pitch = m_keyStick.pitch, .roll = m_keyStick.roll, .yaw = m_keyStick.yaw};
    if (!m_mouseAim && !m_keyAssist) {
        auto ease = [&](float& x, float target) {
            const float rate = std::abs(target) > std::abs(x) && target * x >= 0.0f ? m_aimPilot.gains.keyIn : m_aimPilot.gains.keyOut;
            x += std::clamp(target - x, -rate * dt, rate * dt);
        };
        ease(m_rawStick.pitch, keys.pitch);
        ease(m_rawStick.roll, keys.roll);
        ease(m_rawStick.yaw, keys.yaw);
        c.pitch = m_rawStick.pitch;
        c.roll = m_rawStick.roll;
        c.yaw = m_rawStick.yaw;
        m_aimPilot.reset();
        return;
    }
    m_rawStick = {};
    auto& ph = m_scene->physics();
    MouseAimPilot::State st;
    st.rotation = m_plane->rotation;
    st.angularVelocity = glm::inverse(m_plane->rotation) * ph.angularVelocity(m_plane->physicsBody);
    st.velocity = ph.linearVelocity(m_plane->physicsBody);
    const game::AirplaneControls a = m_mouseAim ? m_aimPilot.fly(st, aimDirection(), dt, keys) : m_aimPilot.flyKeys(st, dt, keys);
    c.pitch = a.pitch;
    c.roll = a.roll;
    c.yaw = a.yaw;
}

game::Combat::World SandboxApp::combatWorld() {
    return {*m_scene, m_particles, m_effects, m_terrain ? m_map.get() : nullptr, &m_multiplayer};
}

// Test gunner (PLANE_GUNNER=1): mouse aim on the gunsight's pipper (or straight at the target while
// there is no solution yet), fire when the nose is on it and the target in range.
void SandboxApp::flyAutoGunner() {
    if (!m_autoGunner || !m_plane || !m_airplane) return;
    if (m_autoGunnerMode == 2) { // PLANE_GUNNER=2: hold the trigger down (tracers, effects)
        m_combat.settings.infiniteAmmo = true;
        m_combat.playerTrigger = true;
        return;
    }
    m_mouseAim = true;
    m_autopilot = false;
    const game::CombatHud h = m_combat.hud(1.0f);
    bool fire = false;
    if (h.target && !h.target->downed && m_airplane->telemetry().wheelsOnGround == 0) {
        const glm::vec3 nose = m_plane->rotation * glm::vec3(0, 0, -1);
        // (The instructor follows a moving aim by itself: the solution is the aim.)
        const glm::vec3 d = h.target->lead ? *h.target->lead : glm::normalize(h.target->position - m_plane->position);
        const float minPitch = m_airplane->telemetry().heightAboveGround < 150.0f ? 0.1f : -1.2f;
        const float yaw = std::atan2(-d.x, -d.z), pitch = std::clamp(std::asin(std::clamp(d.y, -1.0f, 1.0f)), minPitch, 1.3f);
        setAimDirection({-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)});
        const float tol = std::max(std::atan(3.0f / std::max(h.target->range, 1.0f)), glm::radians(0.4f)); // ~3 m at its range
        fire = h.target->lead && h.target->range < h.effectiveRange && glm::dot(nose, *h.target->lead) > std::cos(tol);
        m_airplane->controls.throttle = 1.0f;
    }
    m_combat.playerTrigger = fire;
}

glm::vec3 SandboxApp::aimDirection() const { return glm::normalize(m_aimFrame * glm::vec3(0, 0, -1)); }

void SandboxApp::setAimDirection(glm::vec3 dir) {
    dir = glm::normalize(dir);
    glm::vec3 up = m_aimFrame * glm::vec3(0, 1, 0);
    if (std::abs(glm::dot(up, dir)) > 0.98f) up = std::abs(dir.y) < 0.98f ? glm::vec3(0, 1, 0) : m_aimFrame * glm::vec3(0, 0, 1);
    m_aimFrame = glm::quatLookAt(dir, up);
}

// The mouse turns the aim, and with it the camera, in the view's own frame (right on the mouse is
// right on screen, even through a loop). No limit: drag on and the airplane keeps on turning.
void SandboxApp::moveAim(glm::vec2 mouseDelta) {
    m_aimFrame = glm::normalize(m_aimFrame * glm::angleAxis(-mouseDelta.x * m_mouseSensitivity, glm::vec3(0, 1, 0)) *
                                glm::angleAxis(-mouseDelta.y * m_mouseSensitivity, glm::vec3(1, 0, 0)));
}

// The view's horizon comes level again, strongly when the aim is near level and not at all when it
// points straight up or down (over the top of a loop it rolls upright once the aim comes down).
void SandboxApp::levelAim(float dt) {
    const glm::vec3 dir = aimDirection();
    const float flat = 1.0f - std::abs(dir.y);
    if (flat < 0.01f || dt <= 0.0f) return;
    const glm::quat level = glm::quatLookAt(dir, glm::vec3(0, 1, 0));
    m_aimFrame = glm::normalize(glm::slerp(m_aimFrame, level, 1.0f - std::exp(-dt * 6.0f * flat * flat)));
}

// Mouse-aim camera, as in War Thunder: it looks where the aim is (the mouse turns it), from behind
// and a little above the airplane, so the aim circle sits at the screen center and the airplane, its
// nose cross chasing the circle, is what moves on screen. Hold C to look around without moving the
// aim. It is not rigidly attached: the view eases after the aim, the camera trails the airplane on a
// spring, rolls a little with its bank, widens with speed and shakes with the load.
void SandboxApp::updateAimCamera(float alpha) {
    if (!m_plane) return;
    AimCam& c = m_aimCam;
    const float dt = std::clamp(float(m_frameDt), 0.0f, 0.1f);
    const glm::vec3 p = glm::mix(m_plane->prevPosition, m_plane->position, alpha);
    const auto* t = m_airplane ? &m_airplane->telemetry() : nullptr;
    const glm::vec3 vel = t ? t->velocity : glm::vec3(0.0f);
    if (!c.init || dt <= 0.0f) {
        c = AimCam{.lagRate = c.lagRate, .spring = c.spring, .bankFollow = c.bankFollow, .speedFov = c.speedFov, .shakeScale = c.shakeScale, .baseFov = c.baseFov};
        c.init = true;
        c.rot = m_aimFrame;
        c.anchor = p;
        c.anchorVel = vel;
        c.fov = c.baseFov;
    }
    // The view looks along the aim (the mouse), following it with a little lag; the airplane is
    // what moves on screen, its nose cross chasing the aim circle at the center.
    c.rot = glm::normalize(glm::slerp(c.rot, m_aimFrame, 1.0f - std::exp(-dt * c.lagRate)));
    // Anchor: a critically damped spring that matches the airplane's velocity, so it lags only
    // under acceleration (pulling G, throttle, crashes), never at a steady speed.
    {
        const int n = std::max(1, int(std::ceil(dt / 0.01f)));
        const float h = dt / float(n), w = c.spring;
        for (int i = 0; i < n; ++i) {
            c.anchorVel += (w * w * (p - c.anchor) - 2.0f * w * (c.anchorVel - vel)) * h;
            c.anchor += c.anchorVel * h;
        }
        const glm::vec3 lag = c.anchor - p; // keep it within a few meters (teleports, explosions)
        if (glm::length(lag) > 6.0f) c.anchor = p + glm::normalize(lag) * 6.0f;
    }
    const float speed = t ? t->airspeed : 0.0f;
    const float fast = std::clamp((speed - 40.0f) / 70.0f, 0.0f, 1.0f);
    // Roll a little with the airplane's bank (capped), so turns feel like turns.
    const float bank = t ? t->bank : 0.0f;
    c.roll += (std::clamp(bank * c.bankFollow, -0.2f, 0.2f) - c.roll) * (1.0f - std::exp(-dt * 3.0f));
    // Field of view widens with speed.
    c.fov += (c.baseFov + c.speedFov * fast - c.fov) * (1.0f - std::exp(-dt * 2.0f));
    m_camera.fovY = glm::radians(c.fov);
    // Shake: G load past 2.5, stall buffet, rolling on the ground, a little at high speed.
    float target = 0.0f;
    if (t) {
        target += std::clamp((std::abs(t->gLoad - 1.0f) - 1.5f) * 0.25f, 0.0f, 1.0f);
        if (t->stalled && t->wheelsOnGround == 0) target += 0.8f;
        if (t->wheelsOnGround > 0) target += std::clamp(t->groundSpeed / 30.0f, 0.0f, 1.0f) * 0.5f;
        target += fast * fast * 0.25f;
        target += std::clamp(t->lastImpact / 10.0f, 0.0f, 2.0f);
    }
    c.shake += (target * c.shakeScale - c.shake) * (1.0f - std::exp(-dt * 6.0f));
    c.shakeTime += dt;
    auto wobble = [&](float a, float b, float d) {
        const float s = c.shakeTime;
        return std::sin(s * a) * 0.5f + std::sin(s * b + 1.7f) * 0.3f + std::sin(s * d + 4.1f) * 0.2f;
    };
    const float amp = glm::radians(0.45f) * c.shake;
    const float shYaw = amp * wobble(23.0f, 37.0f, 51.0f), shPitch = amp * wobble(29.0f, 43.0f, 61.0f);

    // Free look (C) orbits around the airplane in the camera's own frame.
    const glm::quat view = c.rot * glm::angleAxis(m_orbitYaw, glm::vec3(0, 1, 0)) *
                           glm::angleAxis(std::clamp(m_orbitPitch, -1.4f, 1.4f), glm::vec3(1, 0, 0));
    const glm::vec3 dir = view * glm::vec3(0, 0, -1), up = view * glm::vec3(0, 1, 0);
    // A bit farther back when fast, and a little above, so the airplane sits slightly below the
    // screen center and the aim circle has room ahead of it.
    const float dist = m_chaseDistance * (1.0f + 0.15f * fast);
    glm::vec3 cam = c.anchor - dir * dist + up * (0.18f * dist);
    cam.y = std::max(cam.y, groundHeight(cam.x, cam.z) + 0.8f);
    m_camera.position = cam;
    m_camera.orientation = view * glm::angleAxis(-c.roll, glm::vec3(0, 0, 1)) *
                           glm::angleAxis(shYaw, glm::vec3(0, 1, 0)) * glm::angleAxis(shPitch, glm::vec3(1, 0, 0));
}

// Aim circle (where the instructor flies to) and the nose cross (where the airplane points).
void SandboxApp::drawAimMarkers() {
    if (!m_plane || m_flyCamera || !m_mouseAim || !m_airplane || m_hud.settings.enabled) return;
    const glm::mat4 vp = m_camera.projection(window().aspectRatio()) * m_camera.view();
    const glm::vec2 size = glm::vec2(window().windowSize());
    auto project = [&](glm::vec3 w, ImVec2& out) {
        const glm::vec4 c = vp * glm::vec4(w, 1.0f);
        if (c.w <= 0.0f) return false;
        const glm::vec2 ndc = glm::vec2(c) / c.w;
        out = ImVec2((ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y);
        return true;
    };
    auto* dl = ImGui::GetBackgroundDrawList();
    ImVec2 a, n;
    const glm::vec3 p = m_plane->position;
    if (project(p + aimDirection() * 1000.0f, a)) dl->AddCircle(a, 9.0f, IM_COL32(255, 255, 255, 220), 24, 2.0f);
    const glm::vec3 nose = m_plane->rotation * glm::vec3(0, 0, -1);
    if (project(p + nose * 1000.0f, n)) {
        const ImU32 col = m_airplane->telemetry().stalled ? IM_COL32(255, 70, 60, 230) : IM_COL32(120, 255, 140, 230);
        dl->AddLine(ImVec2(n.x - 10, n.y), ImVec2(n.x + 10, n.y), col, 2.0f);
        dl->AddLine(ImVec2(n.x, n.y - 10), ImVec2(n.x, n.y + 10), col, 2.0f);
    }
}

void SandboxApp::updateChaseCamera(float alpha) {
    if (!m_plane) return;
    const glm::vec3 p = glm::mix(m_plane->prevPosition, m_plane->position, alpha);
    const glm::quat q = glm::normalize(glm::slerp(m_plane->prevRotation, m_plane->rotation, alpha));
    glm::quat target = q;
    if (!m_chaseFollowBank) {
        const glm::vec3 f = q * glm::vec3(0, 0, -1);
        if (std::abs(f.y) < 0.98f) target = glm::quatLookAt(f, glm::vec3(0, 1, 0));
    }
    target = target * glm::angleAxis(m_orbitYaw, glm::vec3(0, 1, 0)) *
             glm::angleAxis(m_orbitPitch - glm::radians(10.0f), glm::vec3(1, 0, 0));
    const float k = 1.0f - std::exp(-float(m_frameDt) * 6.0f);
    m_chaseRotation = m_chaseInit ? glm::normalize(glm::slerp(m_chaseRotation, target, k)) : target;
    m_chaseInit = true;
    const glm::vec3 focus = p + (m_chaseFollowBank ? q * glm::vec3(0, 1.2f, 0) : glm::vec3(0, 1.2f, 0));
    glm::vec3 cam = focus + m_chaseRotation * glm::vec3(0, 0, m_chaseDistance);
    cam.y = std::max(cam.y, groundHeight(cam.x, cam.z) + 0.8f);
    m_camera.position = cam;
    m_camera.orientation = m_chaseRotation;
}

void SandboxApp::airplaneHud() {
    if (!m_airplane || !m_plane) return;
    if (m_hud.settings.enabled) {
        if (m_flyCamera) return; // debug camera: no HUD
        FighterHudInput in;
        in.viewProj = m_camera.projection(window().aspectRatio()) * m_camera.view();
        in.screen = glm::vec2(window().windowSize());
        in.planeRotation = m_plane->rotation;
        in.telemetry = m_airplane->telemetry();
        in.surfaces = m_airplane->surfaces();
        if (m_mouseAim) in.aim = aimDirection();
        in.time = glfwGetTime();
        in.autopilot = m_autopilot;
        const game::CombatHud combat = m_combat.hud(m_renderAlpha);
        in.combat = &combat;
        m_hud.draw(ImGui::GetBackgroundDrawList(), in);
        return;
    }
    const auto& t = m_airplane->telemetry();
    const auto& c = m_airplane->surfaces();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y - 12.0f), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.45f);
    ImGui::Begin("##hud", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::Text("SPD %3.0f kt  (%3.0f m/s)    ALT %5.0f ft  AGL %5.0f ft    VS %+5.0f ft/min    HDG %03.0f",
                t.airspeed * 1.944f, t.airspeed, t.altitude * 3.281f, t.heightAboveGround * 3.281f, t.verticalSpeed * 196.85f,
                glm::degrees(t.heading));
    ImGui::Text("THR %3.0f%%   FLAPS %s   AoA %+5.1f   G %+4.1f   PITCH %+5.1f   BANK %+6.1f   %s%s",
                c.throttle * 100.0f, c.flaps < 0.25f ? "UP  " : c.flaps < 0.75f ? "HALF" : "FULL", glm::degrees(t.angleOfAttack),
                t.gLoad, glm::degrees(t.pitch), glm::degrees(t.bank), t.wheelsOnGround ? "ON GROUND " : "",
                c.brakes ? "BRAKES" : "");
    if (t.engineHealth < 0.999f || t.wingHealth < 0.999f)
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "DAMAGE  engine %3.0f%%  wings %3.0f%%", t.engineHealth * 100.0f,
                           t.wingHealth * 100.0f);
    if (t.stalled) ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.2f, 1.0f), "STALL");
    if (m_autopilot) ImGui::TextDisabled("test autopilot");
    ImGui::End();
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
    m_cloudRenderer->reloadShaders();
    m_lightSprites->reloadShaders();
    m_lensFlare->reloadShaders();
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
    if (m_multiplayer.online()) { // through the host, so every player gets it in the same order
        m_multiplayer.blast(hit->hit.worldPos, m_carveRadius, m_blastStrength, false);
        return;
    }
    m_selected = nullptr; // the hit object may split or vanish
    m_lastCarved = blast(hit->hit.worldPos, m_carveRadius, m_blastStrength);
}

int SandboxApp::blast(glm::vec3 at, float radius, float strength) {
    const int removed = m_scene->explode(at, radius, strength);
    m_effects.blast(m_particles, m_terrain ? m_map.get() : nullptr, at, radius);
    return removed;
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
    m_multiplayer.setHour(night ? game::kNightHour : game::kDayHour); // (a client: the host decides)
    applyTimeOfDay();
}

void SandboxApp::applyTimeOfDay() {
    m_sky = game::skyAt(m_multiplayer.hour());
    if (!m_sunFromClock) return;
    m_renderSettings.sunDirection = m_sky.lightDirection;
    m_renderSettings.sunColor = m_sky.lightColor;
    m_renderSettings.skyColor = m_sky.skyColor;
    m_renderSettings.horizonColor = m_sky.horizonColor;
    m_renderSettings.groundBounceColor = m_sky.groundBounceColor;
}

void SandboxApp::timeOfDayUi() {
    const double hour = m_multiplayer.hour();
    const int minutes = int(hour * 60.0) % (24 * 60);
    ImGui::Text("Time of day %02d:%02d, %s%s", minutes / 60, minutes % 60,
                m_sky.night() ? "night" : m_sky.sunElevation < 0.1f ? "twilight" : "day", m_sky.moon ? " (moonlight)" : "");
    const bool canSet = m_multiplayer.dayClockAuthority();
    if (!canSet) ImGui::TextDisabled("Set by the host");
    ImGui::BeginDisabled(!canSet);
    float h = float(hour);
    if (ImGui::SliderFloat("Hour", &h, 0.0f, 24.0f, "%.2f")) m_multiplayer.setHour(h);
    bool night = m_sky.night();
    if (ImGui::Checkbox("Night (N)", &night)) setNight(night);
    ImGui::SameLine();
    const game::DayClock& clock = m_multiplayer.dayClock();
    bool stopped = clock.hoursPerSecond <= 0.0f;
    static float dayMinutes = 24.0f; // remembered while stopped
    if (!stopped) dayMinutes = clock.dayMinutes();
    if (ImGui::Checkbox("Stop the clock", &stopped))
        m_multiplayer.setDaySpeed(stopped ? 0.0f : game::DayClock::speedForDay(dayMinutes));
    if (ImGui::SliderFloat("Day length (min)", &dayMinutes, 1.0f, 240.0f, "%.0f", ImGuiSliderFlags_Logarithmic) && !stopped)
        m_multiplayer.setDaySpeed(game::DayClock::speedForDay(dayMinutes));
    ImGui::EndDisabled();
    ImGui::Checkbox("Sun from the time of day", &m_sunFromClock); // off: the sun and sky sliders below (here only)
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
    stroke.paint = uint8_t(m_brushPaint);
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
        ImGui::Text("Far voxel tiles: %d (+%d generating)   Objects drawn: %d   Map memory: %.0f MB", ts.lodTiles,
                    ts.lodGenerating, m_voxelRenderer->stats().objectsDrawn,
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
            const char* names[int(game::TerrainPaint::Count)];
            for (int i = 0; i < int(game::TerrainPaint::Count); ++i) names[i] = game::terrainPaintName(game::TerrainPaint(i));
            ImGui::Combo("Paint", &m_brushPaint, names, int(game::TerrainPaint::Count));
        }
        ImGui::TextDisabled("Hold left mouse on the ground. Flatten levels to where you clicked.");
    }

    // New map from noise.
    if (ImGui::CollapsingHeader("New map from noise")) {
        static const int kSizes[] = {256, 512, 1024, 2048, 4096, 8192, 20000};
        int sizeIdx = 0;
        while (sizeIdx < 6 && kSizes[sizeIdx] < m_mapSize) ++sizeIdx;
        if (ImGui::Combo("Map size (m)", &sizeIdx, "256\0" "512\0" "1024\0" "2048\0" "4096\0" "8192\0" "20000\0")) {
            m_mapSize = kSizes[sizeIdx];
            m_mapCell = m_mapSize <= 512 ? 0.4f : m_mapSize <= 2048 ? 0.5f : m_mapSize <= 8192 ? 1.0f : 2.0f;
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
        ImGui::SeparatorText("Water");
        ImGui::SliderFloat("Land lift", &n.landLift, -20.0f, 40.0f);
        ImGui::SliderFloat("Sea width (m)", &n.oceanWidth, 0.0f, 4000.0f, "%.0f");
        ImGui::SliderFloat("Coastline wander (m)", &n.coastNoise, 0.0f, 2000.0f, "%.0f");
        ImGui::SliderFloat("Sea depth (m)", &n.seaDepth, 2.0f, 200.0f, "%.0f");
        ImGui::SliderFloat("Lake basins", &n.lakeCount, 0.0f, 16.0f, "%.0f");
        ImGui::SliderFloat("Lake radius (m)", &n.lakeRadius, 100.0f, 1500.0f, "%.0f");
        ImGui::SliderFloat("Lake depth (m)", &n.lakeDepth, 2.0f, 60.0f, "%.0f");
        ImGui::SliderFloat("River from area (km2, 0 = none)", &n.riverArea, 0.0f, 40.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("River width at source (m)", &n.riverWidth, 3.0f, 40.0f, "%.0f");
        ImGui::BeginDisabled(m_mapJob.valid());
        if (ImGui::Button("Generate new map (replaces the current one)")) newMap();
        ImGui::EndDisabled();
    }
    if (ImGui::CollapsingHeader("Water & particles")) {
        auto& w = m_renderSettings.waves;
        ImGui::Checkbox("Waves", &w.enabled);
        ImGui::SliderFloat("Wave height (m, half)", &w.amplitude, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Wavelength (m)", &w.wavelength, 2.0f, 60.0f, "%.1f");
        ImGui::SliderFloat("Wave speed", &w.speed, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat2("Wave direction", &w.direction.x, -1.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Foam", &w.foam, 0.0f, 1.0f, "%.2f");
        auto& e = m_effects.settings;
        ImGui::Checkbox("Splashes", &e.splashes);
        ImGui::SameLine();
        ImGui::Checkbox("Plane spray", &e.planeSpray);
        ImGui::SameLine();
        ImGui::Checkbox("Crest spray", &e.crestSpray);
        ImGui::SameLine();
        ImGui::Checkbox("Blast fire", &e.blastFire);
        ImGui::SliderFloat("Splash size", &e.splashScale, 0.1f, 3.0f, "%.2f");
        ImGui::SliderFloat("Crest spray / s", &e.crestSprayRate, 0.0f, 400.0f, "%.0f");
        ImGui::SliderInt("Debris particles per blast", &m_scene->destruction.debrisParticles, 0, 5000);
        int maxP = m_particles.maxParticles();
        if (ImGui::SliderInt("Max particles", &maxP, 1000, 200000, "%d", ImGuiSliderFlags_Logarithmic)) m_particles.setMaxParticles(maxP);
        ImGui::Text("Particles: %d", m_particles.count());
    }
    if (ImGui::CollapsingHeader("Streaming")) {
        ImGui::SliderFloat("Voxel radius (m)", &m_terrainSettings.nearRadius, 10.0f, 120.0f, "%.0f");
        ImGui::SliderFloat("Far radius (m)", &m_terrainSettings.farRadius, 500.0f, 40000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("Sea past the map edge (m)", &m_terrainSettings.beyondMap, 0.0f, 20000.0f, "%.0f");
        ImGui::SliderFloat("Water voxels at most (m deep, 0 = all)", &m_terrainSettings.maxWaterDepth, 0.0f, 60.0f, "%.0f");
        ImGui::SliderInt("Opaque water from far level (0 = never)", &m_terrainSettings.opaqueWaterLevel, 0, 10);
        ImGui::SliderFloat("Far voxel max size (px)", &m_terrainSettings.lodPixels, 0.5f, 8.0f, "%.1f");
        int colIdx = m_terrainSettings.farTileColumns <= 32 ? 0 : m_terrainSettings.farTileColumns <= 64 ? 1 : m_terrainSettings.farTileColumns <= 128 ? 2 : 3;
        if (ImGui::Combo("Far tile columns", &colIdx, "32\0" "64\0" "128\0" "256\0")) m_terrainSettings.farTileColumns = 32 << colIdx;
        ImGui::Checkbox("Smooth shading (not cubic)", &m_terrainSettings.smoothShading);
        // Live (no Apply needed): how new tiles are prepared and added.
        bool live = false;
        live |= ImGui::Checkbox("Prepare tiles in background", &m_terrainSettings.prepareInBackground);
        live |= ImGui::SliderFloat("Tile add budget (ms/frame, 0 = 2 tiles)", &m_terrainSettings.addBudgetMs, 0.0f, 8.0f, "%.1f");
        live |= ImGui::SliderFloat("Prefetch ahead (s of velocity)", &m_terrainSettings.prefetchSeconds, 0.0f, 4.0f, "%.1f");
        ImGui::SliderFloat("Upload budget (ms/frame, 0 = all)", &m_renderSettings.uploadBudgetMs, 0.0f, 8.0f, "%.1f");
        if (live && m_terrain)
            m_terrain->setStreaming(m_terrainSettings.prepareInBackground, m_terrainSettings.addBudgetMs, m_terrainSettings.prefetchSeconds);
        if (ImGui::Button("Apply")) {
            createTerrain();
            buildScene();
        }
    }
}

void SandboxApp::onFixedUpdate(double dt) {
    if (m_paused) return;
    const auto t0 = std::chrono::steady_clock::now();
    if (m_plane && !m_scene->contains(m_plane)) m_plane = nullptr; // fell out of the world or was removed
    if (m_plane && m_airplane) {
        flyPilot(static_cast<float>(dt));
        m_airplane->fixedUpdate(*m_scene, *m_plane, static_cast<float>(dt), [this](float x, float z) { return groundHeight(x, z); });
    }
    const game::Combat::World world = combatWorld();
    m_combat.beforePhysics(world, m_plane, m_airplane.get(), static_cast<float>(dt)); // the bots fly
    m_multiplayer.fixedUpdate(*m_scene, static_cast<float>(dt)); // remote airplanes
    m_scene->fixedUpdate(static_cast<float>(dt));
    m_combat.afterPhysics(world, static_cast<float>(dt)); // guns fire, rounds fly and hit
    if (m_plane && !m_scene->contains(m_plane)) m_plane = nullptr; // shot to pieces
    m_physicsThisFrameMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    ++m_physicsStepsThisFrame;
}

// --- Profiling ----------------------------------------------------------------------

void SandboxApp::readProfileEnv() {
    auto env = [](const char* name) -> const char* {
        const char* v = std::getenv(name);
        return v && *v ? v : nullptr;
    };
    bool any = false;
    if (const char* v = env("PROFILE_CAM")) {
        ProfileCam c;
        if (std::sscanf(v, "%f,%f,%f,%f,%f", &c.position.x, &c.position.y, &c.position.z, &c.yawDeg, &c.pitchDeg) == 5) {
            const char* agl = env("PROFILE_CAM_AGL");
            c.aboveGround = agl && std::atoi(agl) != 0;
            m_profileCam = c;
            any = true;
        } else {
            voxel::log::warn("PROFILE_CAM: expected \"x,y,z,yawDeg,pitchDeg\", got \"", v, "\"");
        }
    }
    if (const char* v = env("PROFILE_LOG")) { m_profileLog = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_CAM2")) {
        ProfileCam c;
        if (std::sscanf(v, "%f,%f,%f,%f,%f", &c.position.x, &c.position.y, &c.position.z, &c.yawDeg, &c.pitchDeg) == 5) {
            c.aboveGround = m_profileCam && m_profileCam->aboveGround;
            m_profileCam2 = c;
            if (const char* t = env("PROFILE_CAM2_T")) m_profileCam2Time = std::atof(t);
        }
    }
    if (const char* v = env("PROFILE_WALK")) {
        glm::vec2 w;
        if (std::sscanf(v, "%f,%f", &w.x, &w.y) == 2) m_profileWalk = w;
    }
    if (const char* v = env("PROFILE_BLAST")) {
        glm::vec4 b;
        if (std::sscanf(v, "%f,%f,%f,%f", &b.x, &b.y, &b.z, &b.w) == 4) {
            m_profileBlast = b;
            if (const char* t = env("PROFILE_BLAST_T")) m_profileBlastTime = std::atof(t);
        }
    }
    if (const char* v = env("PROFILE_SHADOWS")) { m_renderSettings.shadows = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_SSAO")) { m_renderSettings.ssao = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_FAR_SHADOWS")) { m_renderSettings.farTerrainShadows = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_LOD_PIXELS")) { m_terrainSettings.lodPixels = float(std::atof(v)); any = true; }
    if (const char* v = env("PROFILE_FAR_COLUMNS")) { m_terrainSettings.farTileColumns = std::atoi(v); any = true; }
    if (const char* v = env("PROFILE_VSYNC")) { window().setVSync(std::atoi(v) != 0); any = true; }
    if (const char* v = env("PROFILE_EARLYZ")) { m_renderSettings.earlyZ = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_SELF_SHADOWS")) { m_renderSettings.selfShadows = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_SHOW_NORMALS")) { m_renderSettings.showNormals = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_SKIP")) { m_renderSettings.skipEmpty = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_SKIP_TOGGLE")) { m_profileSkipToggle = std::atof(v); any = true; }
    if (const char* v = env("PROFILE_SHADOW_CACHE")) { m_renderSettings.shadowCache = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_TERRAIN_CULL")) { m_renderSettings.cullHiddenFarTerrain = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_TERRAIN_EARLY")) { m_renderSettings.terrainEarlyTest = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_TERRAIN_CULL_TOGGLE")) { m_profileTerrainCullToggle = std::atof(v); any = true; }
    if (const char* v = env("PROFILE_COARSE")) { m_renderSettings.coarseDepth = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_COARSE_DIV")) { m_renderSettings.coarseDepthDiv = std::atoi(v); any = true; }
    if (const char* v = env("PROFILE_COARSE_TOGGLE")) { m_profileCoarseToggle = std::atof(v); any = true; }
    if (const char* v = env("PROFILE_COUNT")) { m_renderSettings.countFragments = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_CLOUDS")) { m_cloudSettings.enabled = std::atoi(v) != 0; any = true; }
    if (const char* v = env("PROFILE_WEATHER")) { // Clear, Fair, Cloudy, Overcast, Thunderstorm
        for (int i = 0; i < int(game::Weather::Custom); ++i)
            if (std::string(v) == game::kWeatherNames[i]) game::applyWeather(m_cloudSettings, m_weather = game::Weather(i));
    }
    if (const char* v = env("PROFILE_CLOUD_COVERAGE")) m_cloudSettings.cumulus.coverage = float(std::atof(v));
    if (const char* v = env("PROFILE_CLOUD_STRATUS")) m_cloudSettings.stratus.enabled = std::atoi(v) != 0;
    if (const char* v = env("PROFILE_CLOUD_CIRRUS")) m_cloudSettings.cirrus.enabled = std::atoi(v) != 0;
    if (const char* v = env("PROFILE_CLOUD_SHADOWS")) m_cloudSettings.shadows = std::atoi(v) != 0;
    if (const char* v = env("PROFILE_CLOUD_DIV")) m_cloudSettings.resolutionDiv = std::atoi(v);
    // Features of setProfileFeature, set once at startup.
    const std::pair<const char*, int> kFeatureVars[] = {{"PROFILE_STREAM", 5}, {"PROFILE_COARSE_SHADOWS", 6},
                                                        {"PROFILE_SSAO_HALF", 7}, {"PROFILE_SSAO_TEMPORAL", 8},
                                                        {"PROFILE_VOXEL_AO", 9}};
    for (const auto& [name, feature] : kFeatureVars)
        if (const char* v = env(name)) { setProfileFeature(feature, std::atoi(v) != 0); any = true; }
    if (const char* v = env("PROFILE_TOGGLE")) {
        // "feature:seconds,feature:seconds"
        const std::string s = v;
        for (size_t at = 0; at < s.size();) {
            size_t end = s.find(',', at);
            if (end == std::string::npos) end = s.size();
            int feature = 0;
            double period = 0.0;
            const std::string item = s.substr(at, end - at);
            char* rest = nullptr;
            feature = int(std::strtol(item.c_str(), &rest, 10));
            if (rest && *rest == ':') period = std::strtod(rest + 1, nullptr);
            if (period > 0.0)
                m_profileToggles.push_back({feature, period});
            at = end + 1;
        }
        any = true;
    }
    if (const char* v = env("PROFILE_FRAMES")) {
        m_frameLog = std::make_unique<std::ofstream>(v);
        if (*m_frameLog)
            *m_frameLog << ("t,frame_ms,physics_ms,steps,terrain_ms,render_ms,imgui_ms,swap_ms,features,"
                                     "tiles_added,tiles_removed,add_ms,add_conn_ms,add_body_ms,remove_ms,lod_ms,ready,"
                                     "generating,worker_gen_ms,worker_prep_ms,uploads_new,uploads_edited,uploads_deferred,"
                                     "uploads_prepared,upload_ms,occ_ms,bytes,cascades_redrawn,gpu_total,gpu_shadow,gpu_c0,"
                                     "gpu_c1,gpu_c2,gpu_c3,gpu_main,gpu_ssao,gpu_composite,gpu_valid,lod_select,lod_swap,lod_launch,"
                                     "gpu_release,gpu_delete,deleted\n") << std::flush;
        any = true;
    }
    if (const char* v = env("PROFILE_SCREENSHOT")) m_screenshotPath = v;
    if (const char* v = env("PROFILE_SCREENSHOT_T")) m_screenshotTime = std::atof(v);
    if (const char* v = env("PROFILE_SCREENSHOT_AB")) m_screenshotAB = std::atoi(v);
    if (const char* v = env("PROFILE_SCREENSHOT_HUD")) { // the game view with its HUD, no debug panel
        m_screenshotWithHud = std::atoi(v) != 0;
        if (m_screenshotWithHud) m_showDebug = false;
    }
    if (const char* v = env("PLANE_AUTO")) m_autopilot = std::atoi(v) != 0; // test pilot flies the airplane
    if (const char* v = env("PLANE_SPAWN")) {
        glm::vec4 p;
        float speed = 60.0f;
        if (std::sscanf(v, "%f,%f,%f,%f,%f", &p.x, &p.y, &p.z, &p.w, &speed) >= 4) {
            m_planeSpawn = p;
            m_planeSpawnSpeed = speed;
        }
    }
    if (const char* v = env("PROFILE_FREE_CURSOR")) m_freeCursor = std::atoi(v) != 0; // start with the cursor shown (Tab)
    // VOXEL_SOFT_CURSOR=1: hide the system cursor and let ImGui draw it in the frame (test for
    // compositor stalls while the free cursor moves).
    if (const char* v = env("VOXEL_SOFT_CURSOR")) ImGui::GetIO().MouseDrawCursor = std::atoi(v) != 0;
    if (const char* v = env("PLANE_FLY_CAM")) m_flyCamera = std::atoi(v) != 0;
    // Time of day: DAY_HOUR=0..24 to start at, DAY_MINUTES=real minutes a day lasts (0: stopped).
    // Profiling runs stop the clock (the same light in every run), at 10:00 unless set.
    if (any) m_multiplayer.setDaySpeed(0.0f);
    if (const char* v = env("DAY_MINUTES")) m_multiplayer.setDaySpeed(game::DayClock::speedForDay(float(std::atof(v))));
    if (const char* v = env("PROFILE_NIGHT")) setNight(std::atoi(v) != 0);
    if (const char* v = env("DAY_HOUR")) m_multiplayer.setHour(std::atof(v));
    if (any) {
        m_renderSettings.gpuTimers = true;
        voxel::log::info("Profiling: shadows ", m_renderSettings.shadows, ", ssao ", m_renderSettings.ssao,
                         ", far terrain shadows ", m_renderSettings.farTerrainShadows, ", earlyZ ", m_renderSettings.earlyZ, ", skipEmpty ", m_renderSettings.skipEmpty, ", lodPixels ",
                         m_terrainSettings.lodPixels, ", farTileColumns ", m_terrainSettings.farTileColumns, ", vsync ",
                         window().vsync());
    }
}

void SandboxApp::applyProfileCamera() {
    double elapsed = m_profileStart > 0.0 ? glfwGetTime() - m_profileStart : 0.0;
    // While PROFILE_SCREENSHOT_AB takes its two pictures, time stands still for the profile camera
    // too (PROFILE_WALK), so both show the same view.
    if (m_abStage != 0) elapsed = m_abElapsed;
    else m_abElapsed = elapsed;
    // Timed blast (PROFILE_BLAST="x,z,radius,strength", PROFILE_BLAST_T): on the ground at x, z.
    if (m_profileBlast && m_map && elapsed >= m_profileBlastTime) {
        const glm::vec4 b = *m_profileBlast;
        const glm::vec3 at(b.x, m_map->height(b.x, b.y), b.y);
        int removed = 0;
        if (m_multiplayer.online()) m_multiplayer.blast(at, b.z, b.w, false);
        else removed = blast(at, b.z, b.w);
        voxel::log::info("PROFILE blast at t=", elapsed, " (", at.x, ", ", at.y, ", ", at.z, ") radius ", b.z,
                         ": ", removed, " voxels");
        m_profileBlast.reset();
    }
    // Second camera after PROFILE_CAM2_T seconds (a teleport).
    const ProfileCam* cam = m_profileCam ? &*m_profileCam : nullptr;
    if (m_profileCam2 && elapsed >= m_profileCam2Time) {
        if (!m_profileCam2Logged) voxel::log::info("PROFILE teleport at t=", elapsed);
        m_profileCam2Logged = true;
        cam = &*m_profileCam2;
    }
    // A/B in one run (PROFILE_SKIP_TOGGLE=seconds): empty-space skipping on, off, on, ...
    if (m_profileSkipToggle > 0.0 && m_abStage == 0) m_renderSettings.skipEmpty = int(elapsed / m_profileSkipToggle) % 2 == 0;
    if (m_profileTerrainCullToggle > 0.0 && m_abStage == 0) setProfileFeature(3, int(elapsed / m_profileTerrainCullToggle) % 2 == 0);
    if (m_profileCoarseToggle > 0.0 && m_abStage == 0) setProfileFeature(4, int(elapsed / m_profileCoarseToggle) % 2 == 0);
    if (m_abStage == 0)
        for (const auto& [feature, period] : m_profileToggles) setProfileFeature(feature, int(elapsed / period) % 2 == 0);
    if (!cam) return;
    glm::vec3 p = cam->position;
    if (m_profileWalk) p += glm::vec3(m_profileWalk->x, 0.0f, m_profileWalk->y) * float(elapsed); // PROFILE_WALK
    if (cam->aboveGround && m_map) p.y += m_map->height(p.x, p.z);
    m_camera.position = p;
    m_camera.yaw = glm::radians(cam->yawDeg);
    m_camera.pitch = glm::radians(cam->pitchDeg);
    m_camera.orientation.reset(); // yaw and pitch, not the chase camera's orientation
}

void SandboxApp::setProfileFeature(int feature, bool on) {
    if (feature == 1) m_renderSettings.skipEmpty = on;
    if (feature == 3) m_renderSettings.cullHiddenFarTerrain = m_renderSettings.terrainEarlyTest = on;
    if (feature == 4) m_renderSettings.coarseDepth = on;
    if (feature == 5) {
        // On: tile work in the background, 2 ms add and upload budgets, prefetch. Off: as before (2
        // tiles a frame with connectivity and shape on the main thread, every upload at once).
        m_terrainSettings.prepareInBackground = on;
        m_terrainSettings.addBudgetMs = on ? 2.0f : 0.0f;
        m_terrainSettings.prefetchSeconds = on ? 1.5f : 0.0f;
        m_renderSettings.uploadBudgetMs = on ? 2.0f : 0.0f;
        if (m_terrain) m_terrain->setStreaming(on, m_terrainSettings.addBudgetMs, m_terrainSettings.prefetchSeconds);
    }
    if (feature == 6) m_renderSettings.coarseTerrainShadows = on;
    if (feature == 7) m_renderSettings.ssaoHalfRes = on;
    if (feature == 8) m_renderSettings.ssaoTemporal = on;
    if (feature == 9) m_renderSettings.ambientOcclusion = on;
    if (feature == 10) m_renderSettings.shadowFarRedrawFrames = on ? 8 : 0;
}

unsigned SandboxApp::profileFeatureBits() const {
    const auto& r = m_renderSettings;
    return (m_terrainSettings.prepareInBackground ? 1u : 0u) | (r.coarseTerrainShadows ? 2u : 0u) | (r.ssaoHalfRes ? 4u : 0u) |
           (r.ssaoTemporal ? 8u : 0u) | (r.ambientOcclusion ? 16u : 0u) | (r.ssao ? 32u : 0u) | (r.shadowCache ? 64u : 0u) |
           (r.shadowFarRedrawFrames > 0 ? 128u : 0u);
}

void SandboxApp::writeFrameRow(double frameMs) {
    const FrameRow& f = m_frameRow;
    if (!m_frameLog || !f.valid) return;
    const auto& t = f.terrain;
    const auto& s = f.render;
    char line[768];
    std::snprintf(line, sizeof(line),
                 "%.4f,%.3f,%.3f,%d,%.3f,%.3f,%.3f,%.3f,%u,%d,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%d,%.2f,%.2f,%d,%d,%d,%d,%.3f,%.3f,%zu,"
                 "%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%d\n",
                 f.t, frameMs, f.physicsMs, f.physicsSteps, f.terrainMs, f.renderMs, imguiMs(), swapMs(), f.features,
                 t.tilesAdded, t.tilesRemoved, t.addMs, t.addConnectivityMs, t.addBodyMs, t.removeMs, t.lodMs, t.readyTiles,
                 t.generatingTiles, t.workerGenMs, t.workerPrepareMs, s.uploadsNew, s.uploadsEdited, s.uploadsDeferred,
                 s.uploadsPrepared, s.uploadMs, s.occupancyMs, s.bytesUploaded, s.shadowCascadesRedrawn, s.gpuTotalMs,
                 s.gpuShadowMs, s.gpuShadowCascadeMs[0], s.gpuShadowCascadeMs[1], s.gpuShadowCascadeMs[2],
                 s.gpuShadowCascadeMs[3], s.gpuMainMs, s.gpuSsaoMs, s.gpuCompositeMs, s.gpuValid ? 1 : 0,
                 t.lodSelectMs, t.lodSwapMs, t.lodLaunchMs, t.gpuReleaseMs, s.deleteMs, s.volumesDeleted);
    *m_frameLog << line;
}

void SandboxApp::profileFrame(double dt) {
    const auto& s = m_voxelRenderer->stats();
    const float values[] = {
        float(dt * 1000.0), m_cpuTerrainMs, m_cpuPhysicsMs, m_cpuRenderMs, imguiMs(), swapMs(),
        s.gpuTotalMs, s.gpuShadowMs, s.gpuShadowCascadeMs[0], s.gpuShadowCascadeMs[1], s.gpuShadowCascadeMs[2],
        s.gpuShadowCascadeMs[3], s.gpuPointShadowMs, s.gpuClusterMs, s.gpuMainMs, s.gpuSkyGroundMs, s.gpuGlassMs,
        s.gpuSsaoMs, s.gpuCompositeMs, float(s.pointShadowFacesRendered), float(s.pointShadowDraws),
        float(s.shadowCascadesRedrawn), s.gpuCoarseMs};
    constexpr size_t kCount = sizeof(values) / sizeof(values[0]);
    if (m_profileSums.size() != kCount) m_profileSums.assign(kCount, 0.0);
    const double now = glfwGetTime();
    if (m_profileFrames == 0 && m_profileWindowStart == 0.0) m_profileWindowStart = m_profileStart = now;
    for (size_t i = 0; i < kCount; ++i) m_profileSums[i] += values[i];
    ++m_profileFrames;
    if (now - m_profileWindowStart < 1.0) return;

    if (m_profileLog) {
        std::vector<double> a(kCount);
        for (size_t i = 0; i < kCount; ++i) a[i] = m_profileSums[i] / m_profileFrames;
        const double fps = m_profileFrames / (now - m_profileWindowStart);
        // Far tiles: how tall they are, and the longest DDA loop the voxel shader allows for one.
        int farCount = 0, maxSteps = 0, maxH = 0;
        double sumH = 0.0;
        if (m_terrain)
            for (const voxel::VoxelObject* o : m_terrain->lodObjects()) {
                const glm::ivec3 d = o->dims();
                ++farCount;
                sumH += d.y;
                maxH = std::max(maxH, d.y);
                maxSteps = std::max(maxSteps, d.x + d.y + d.z + 2);
            }
        const voxel::Terrain::Stats ts = m_terrain ? m_terrain->stats() : voxel::Terrain::Stats{};
        // Objects whose transform changed this step (they invalidate cached point shadows).
        int moving = 0;
        std::string movingNames;
        for (const auto& o : m_scene->objects())
            if (o->position != o->prevPosition || o->rotation != o->prevRotation) {
                if (++moving <= 4) movingNames += " " + o->name;
            }
        const glm::ivec2 fb = window().framebufferSize();
        const auto& occ = m_voxelRenderer->occupancyTiming();
        double editMs = 0.0;
        int editChunks = 0;
        for (const auto& o : occ) { editMs += o.partialMs; editChunks += o.partialChunks; }
        char line[2560];
        std::snprintf(line, sizeof(line),
                      "PROFILE t=%.0f fps=%.1f frame=%.2f | cpu terrain=%.2f physics=%.2f(%d steps) render=%.2f imgui=%.2f swap=%.2f"
                      " | gpu total=%.2f shadow=%.2f [%.2f %.2f %.2f %.2f] ptShadow=%.2f clusters=%.2f main=%.2f skyGround=%.2f"
                      " glass=%.2f ssao=%.2f composite=%.2f coarse=%.2fms%s"
                      " | drawn main=%d (far %d, inside %d) cascades=[%d %d %d %d] (far [%d %d %d %d]) lights=%d shadowed=%d ptFaces/frame=%.2f ptDraws/frame=%.1f sunCacheRedraws/frame=%.2f"
                      " | terrain near=%d (+%d) far=%d (+%d) staged=%d kept=%d farH avg=%.0f max=%d maxSteps=%d vox3D=%.0fMB (far %.0fMB) occ=%.2fMB"
                      " | occBuild near %.3fms/tile (%d) far %.3fms/tile (%d) obj %.3fms (%d) edits %.3fms/chunk (%d chunks)"
                      " | %dx%d vsync=%d skip=%d tcull=%d tearly=%d farCulled=%d cdepth=%d (1/%d, %.2fMB) moving=%d%s particles=%d",
                      now - m_profileStart, fps, a[0], a[1], a[2], m_physicsSteps, a[3], a[4], a[5], a[6], a[7], a[8], a[9],
                      a[10], a[11], a[12], a[13], a[14], a[15], a[16], a[17], a[18], a[22], s.gpuValid ? "" : " (gpu n/a)",
                      s.objectsDrawn, s.farObjectsDrawn, s.insideObjectsDrawn, s.shadowCascadeDrawn[0], s.shadowCascadeDrawn[1],
                      s.shadowCascadeDrawn[2], s.shadowCascadeDrawn[3], s.shadowCascadeFarDrawn[0],
                      s.shadowCascadeFarDrawn[1], s.shadowCascadeFarDrawn[2], s.shadowCascadeFarDrawn[3], s.lights,
                      s.shadowedLights, a[19], a[20], a[21], ts.loadedTiles,
                      ts.generatingTiles, ts.lodTiles, ts.lodGenerating, ts.lodStaged, ts.lodKept, farCount ? sumH / farCount : 0.0, maxH, maxSteps,
                      double(s.voxelTextureBytes) / 1048576.0, double(s.farVoxelTextureBytes) / 1048576.0,
                      double(s.occupancyBytes) / 1048576.0, occ[1].fullBuilds ? occ[1].fullMs / occ[1].fullBuilds : 0.0,
                      occ[1].fullBuilds, occ[2].fullBuilds ? occ[2].fullMs / occ[2].fullBuilds : 0.0, occ[2].fullBuilds,
                      occ[0].fullBuilds ? occ[0].fullMs / occ[0].fullBuilds : 0.0, occ[0].fullBuilds, editChunks ? editMs / editChunks : 0.0,
                      editChunks, fb.x, fb.y,
                      window().vsync() ? 1 : 0, m_renderSettings.skipEmpty ? 1 : 0, m_renderSettings.cullHiddenFarTerrain ? 1 : 0,
                      m_renderSettings.terrainEarlyTest ? 1 : 0, s.farObjectsCulled, m_renderSettings.coarseDepth ? 1 : 0,
                      m_renderSettings.coarseDepthDiv, double(s.coarseBytes) / 1048576.0, moving, movingNames.c_str(), m_particles.count());
        voxel::log::info(line);
        if (s.fragCountsValid) {
            // Per pixel of the screen: fragments that ran the shader, rejected by early Z, missed,
            // rejected after / before the march, written; DDA steps in total and wasted on late rejects.
            const double px = double(fb.x) * fb.y;
            std::string c = "PROFILE counts (per pixel)";
            const char* roles[3] = {"objects", "near", "far"};
            for (int r = 0; r < 3; ++r) {
                const uint32_t* f = s.fragCounts[r];
                using S = voxel::VoxelRenderStats;
                char buf[320];
                std::snprintf(buf, sizeof(buf), " | %s frags=%.3f earlyZ=%.3f miss=%.3f coarseRej=%.3f lateRej=%.3f earlyRej=%.3f written=%.3f steps=%.2f lateRejSteps=%.2f",
                              roles[r], f[S::kFragShaded] / px, f[S::kFragEarlyZ] / px, f[S::kFragMiss] / px, f[S::kFragCoarseReject] / px,
                              f[S::kFragLateReject] / px, f[S::kFragEarlyReject] / px, f[S::kFragWritten] / px,
                              f[S::kFragSteps] / px, f[S::kFragLateRejectSteps] / px);
                c += buf;
            }
            voxel::log::info(c);
        }
    }
    std::fill(m_profileSums.begin(), m_profileSums.end(), 0.0);
    m_profileFrames = 0;
    m_profileWindowStart = now;
}

void SandboxApp::profilerUI() {
    if (!ImGui::CollapsingHeader("Profiler", ImGuiTreeNodeFlags_DefaultOpen)) return;
    const auto& s = m_voxelRenderer->stats();
    ImGui::Text("CPU ms: terrain %.2f  physics %.2f (%d steps)  render %.2f  imgui %.2f  swap %.2f", m_cpuTerrainMs,
                m_cpuPhysicsMs, m_physicsSteps, m_cpuRenderMs, imguiMs(), swapMs());
    ImGui::Checkbox("GPU timers", &m_renderSettings.gpuTimers);
    ImGui::SameLine();
    ImGui::Checkbox("Far terrain casts shadows", &m_renderSettings.farTerrainShadows);
    ImGui::SameLine();
    ImGui::Checkbox("Early Z", &m_renderSettings.earlyZ);
    ImGui::SameLine();
    ImGui::Checkbox("Cache sun shadows", &m_renderSettings.shadowCache);
    ImGui::SliderInt("Far cascade redraw interval (frames)", &m_renderSettings.shadowFarRedrawFrames, 0, 30);
    ImGui::SameLine();
    ImGui::Checkbox("Skip empty space", &m_renderSettings.skipEmpty);
    ImGui::Checkbox("Cull far terrain under near", &m_renderSettings.cullHiddenFarTerrain);
    ImGui::SameLine();
    ImGui::Checkbox("Early terrain test", &m_renderSettings.terrainEarlyTest);
    ImGui::SameLine();
    ImGui::Checkbox("Count fragments (slow)", &m_renderSettings.countFragments);
    ImGui::Checkbox("Coarse depth pre-pass", &m_renderSettings.coarseDepth);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80.0f);
    ImGui::SliderInt("Coarse 1/n", &m_renderSettings.coarseDepthDiv, 2, 8);
    if (m_renderSettings.gpuTimers && s.gpuValid) {
        ImGui::Text("GPU ms: total %.2f", s.gpuTotalMs);
        ImGui::Text("  sun shadows %.2f  [%.2f %.2f %.2f %.2f]   point shadows %.2f", s.gpuShadowMs,
                    s.gpuShadowCascadeMs[0], s.gpuShadowCascadeMs[1], s.gpuShadowCascadeMs[2], s.gpuShadowCascadeMs[3],
                    s.gpuPointShadowMs);
        ImGui::Text("  coarse depth %.2f  main %.2f  sky/ground %.2f  glass %.2f  SSAO %.2f  clusters %.2f  composite %.2f", s.gpuCoarseMs, s.gpuMainMs,
                    s.gpuSkyGroundMs, s.gpuGlassMs, s.gpuSsaoMs, s.gpuClusterMs, s.gpuCompositeMs);
    }
    ImGui::Text("Drawn: main %d (far %d, %d far culled)   cascades %d %d %d %d (far %d %d %d %d)", s.objectsDrawn, s.farObjectsDrawn, s.farObjectsCulled,
                s.shadowCascadeDrawn[0], s.shadowCascadeDrawn[1], s.shadowCascadeDrawn[2], s.shadowCascadeDrawn[3],
                s.shadowCascadeFarDrawn[0], s.shadowCascadeFarDrawn[1], s.shadowCascadeFarDrawn[2],
                s.shadowCascadeFarDrawn[3]);
    ImGui::Text("Voxel textures: %.0f MB (far tiles %.0f MB)", double(s.voxelTextureBytes) / 1048576.0,
                double(s.farVoxelTextureBytes) / 1048576.0);
}

void SandboxApp::onUpdate(double dt) {
    auto& in = input();
    m_cpuPhysicsMs = m_physicsThisFrameMs; // this frame's fixed steps ran just before onUpdate
    m_physicsSteps = m_physicsStepsThisFrame;
    m_physicsThisFrameMs = 0.0f;
    m_physicsStepsThisFrame = 0;
    writeFrameRow(dt * 1000.0); // the frame that just ended (PROFILE_FRAMES)
    m_frameRow = {};
    m_frameRow.t = m_profileStart > 0.0 ? glfwGetTime() - m_profileStart : 0.0;
    m_frameRow.physicsMs = m_cpuPhysicsMs;
    m_frameRow.physicsSteps = m_physicsSteps;
    m_cloudRenderer->update(float(dt), m_cloudSettings);

    m_frameDt = dt;
    if (m_plane && !m_scene->contains(m_plane)) m_plane = nullptr;
    const bool flying = m_plane && !m_flyCamera; // the airplane has the controls

    // Mouse look is always on; Tab frees the cursor for the panels (then hold RMB to look).
    if (gameHasKeyboard() && in.keyPressed(GLFW_KEY_TAB)) m_freeCursor = !m_freeCursor;
    if (gameHasKeyboard() && in.keyPressed(GLFW_KEY_V)) setFlyCamera(!m_flyCamera || !m_plane);
    m_cameraController.holdToLook = m_freeCursor;
    const bool uiHasMouse = voxel::ImGuiLayer::wantsMouse() && !window().cursorCaptured();
    bool looking = false;
    if (flying) {
        looking = !uiHasMouse && (!m_freeCursor || in.mouseDown(GLFW_MOUSE_BUTTON_RIGHT));
        const glm::vec2 md = looking ? in.mouseDelta() : glm::vec2(0.0f);
        const bool keysFree = gameHasKeyboard();
        if (keysFree && in.keyPressed(GLFW_KEY_M)) {
            m_mouseAim = !m_mouseAim;
            if (m_mouseAim) setAimDirection(m_plane->rotation * glm::vec3(0, 0, -1)); // (from where it flies now)
        }
        m_freeLook = keysFree && in.keyDown(GLFW_KEY_C);
        if (m_mouseAim && !m_freeLook) {
            // The mouse turns the aim and the camera with it (free look springs back quickly).
            if (glm::dot(md, md) > 0.0f) moveAim(md);
            const float k = std::exp(-float(dt) * 8.0f);
            m_orbitYaw *= k;
            m_orbitPitch *= k;
        } else if (glm::dot(md, md) > 0.0f) {
            // Look around the airplane; in keyboard mode it drifts back behind it when the mouse rests.
            m_orbitYaw -= md.x * 0.003f;
            m_orbitPitch = std::clamp(m_orbitPitch - md.y * 0.003f, glm::radians(-80.0f), glm::radians(80.0f));
            m_lastOrbitInput = glfwGetTime();
        } else if (!m_mouseAim && glfwGetTime() - m_lastOrbitInput > 1.5) {
            const float k = std::exp(-float(dt) * 2.0f);
            m_orbitYaw *= k;
            m_orbitPitch *= k;
        }
        if (looking && in.scrollDelta() != 0.0f) m_chaseDistance = std::clamp(m_chaseDistance * std::pow(0.9f, in.scrollDelta()), 6.0f, 80.0f);
        if (!m_mouseAim && keysFree && in.keyPressed(GLFW_KEY_C)) m_orbitYaw = m_orbitPitch = 0.0f;
        if (m_mouseAim) levelAim(float(dt));
    } else {
        looking = !uiHasMouse && m_cameraController.update(m_camera, in, static_cast<float>(dt));
    }
    window().setCursorCaptured(looking);
    updateAirplaneControls(static_cast<float>(dt));
    // Guns: LMB fires (not while a panel or the terrain brush has the mouse), MMB or T locks the airplane
    // nearest the aim (the view center while looking around with C; again: the next one), K adds a bot.
    m_combat.playerTrigger = flying && !uiHasMouse && m_brushMode == 0 && in.mouseDown(GLFW_MOUSE_BUTTON_LEFT);
    if (flying && ((!uiHasMouse && in.mousePressed(GLFW_MOUSE_BUTTON_MIDDLE)) || (gameHasKeyboard() && in.keyPressed(GLFW_KEY_T)))) {
        if (m_mouseAim && !m_freeLook) m_combat.targetAt(m_plane->position, aimDirection());
        else m_combat.targetAt(m_camera.position, m_camera.forward());
    }
    if (gameHasKeyboard() && in.keyPressed(GLFW_KEY_K)) m_combat.settings.bots = std::min(m_combat.settings.bots + 1, 12);
    flyAutoGunner();
    applyProfileCamera();

    if (m_terrain && m_brushMode != 0) updateBrush(static_cast<float>(dt));
    else if (!flying && !uiHasMouse && in.mousePressed(GLFW_MOUSE_BUTTON_LEFT)) explodeAtCursor();

    m_hoverMaterial = nullptr;
    if (!uiHasMouse) {
        auto [origin, dir] = mouseRay();
        if (auto hit = m_scene->raycast(origin, dir, 200.0f))
            m_hoverMaterial = voxel::materialInfo(hit->object->materialAt(hit->hit.voxel)).name;
    }

    // F11 works even while a UI field has the keyboard: it types nothing there.
    if (in.keyPressed(GLFW_KEY_F11)) window().toggleFullscreen();
    if (gameHasKeyboard()) {
        if (in.keyPressed(GLFW_KEY_ESCAPE)) quit();
        if (in.keyPressed(GLFW_KEY_F1)) m_showDebug = !m_showDebug;
        if (in.keyPressed(GLFW_KEY_F5)) reloadShaders();
        if (in.keyPressed(GLFW_KEY_R)) buildScene();
        if (in.keyPressed(GLFW_KEY_F) && !flying) throwCrate();
        if (in.keyPressed(GLFW_KEY_G)) spawnInAir();
        if (in.keyPressed(GLFW_KEY_H)) {
            if (m_runway && m_terrain) spawnOnRunway();
            else buildScene();
        }
        if (in.keyPressed(GLFW_KEY_P)) m_paused = !m_paused;
        if (in.keyPressed(GLFW_KEY_N)) setNight(!m_sky.night());
        if (in.keyPressed(GLFW_KEY_L) && !uiHasMouse) placeLightAtCursor();
    }

    pollMapJob();
    // Until the first map is ready there is nothing to play, and drawing frames as fast as the
    // screen allows takes power the map generation needs (laptops share it between the CPU and the
    // GPU: about twice as long at full frame rate). About 15 frames a second is enough to watch the bar.
    if (m_mapJob.valid() && !m_map && !std::getenv("MAP_LOAD_FULL_FPS"))
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    if (m_planeSpawn && m_map && m_terrain) {
        const glm::vec4 p = *m_planeSpawn;
        m_planeSpawn.reset();
        spawnAirplane(glm::vec3(p), glm::angleAxis(glm::radians(-p.w), glm::vec3(0, 1, 0)), m_planeSpawnSpeed, 0.75f);
        m_holdAltitude = p.y;
        setFlyCamera(false);
    }
    applyProfileCamera(); // again: the map may have just arrived
    {
        // The host checks hits against our guns (as the Combat panel has them now).
        const game::GunSpec& g = m_combat.settings.gun;
        auto& rules = m_multiplayer.hitRules;
        rules.round = g.round;
        rules.roundsPerSecond = 2.0f * g.roundsPerMinute / 60.0f * 1.3f; // two guns, some slack
        rules.maxHoles = g.maxHoles;
        rules.maxRadius = g.damageRadius + 0.01f;
        rules.maxStrength = g.damageStrength + 0.01f;
        const auto local = m_combat.localPlanes(m_plane, m_planeSerial); // the player and the bots
        m_multiplayer.update(*m_scene, local, glfwGetTime());
    }
    const auto t0 = std::chrono::steady_clock::now();
    if (m_terrain) {
        m_terrain->setView(m_camera.fovY, window().framebufferSize().y);
        m_terrain->update(*m_scene, m_camera.position);
    }
    m_cpuTerrainMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    m_frameRow.terrainMs = m_cpuTerrainMs;
    if (m_terrain) m_frameRow.terrain = m_terrain->stats();

    // Waves and particles (spray, splashes, debris).
    m_particles.frozen = m_paused;
    if (!m_paused) {
        m_renderSettings.waves.time += float(dt);
        m_effects.update(float(dt), m_particles, *m_scene, m_terrain ? m_map.get() : nullptr, m_renderSettings.waves,
                         m_camera.position, m_plane);
        m_combat.update(combatWorld(), float(dt)); // smoke from damaged airplanes
        m_particles.update(float(dt));
    }

    float fps = dt > 0.0 ? static_cast<float>(1.0 / dt) : 0.0f;
    m_fpsSmoothed = m_fpsSmoothed == 0.0f ? fps : m_fpsSmoothed * 0.95f + fps * 0.05f;
    profileFrame(dt);
}

void SandboxApp::onRender(double alpha) {
    // The renderer clears and draws sky, ground, shadows and voxel objects.
    const auto t0 = std::chrono::steady_clock::now();
    if (m_abStage > 0 && m_screenshotAB != 2) setProfileFeature(m_screenshotAB, m_abStage <= 3); // PROFILE_SCREENSHOT_AB
    if (m_plane && !m_flyCamera && !m_profileCam) {
        const float a = m_paused ? 1.0f : static_cast<float>(alpha);
        if (m_mouseAim) updateAimCamera(a);
        else {
            m_aimCam.init = false;
            m_camera.fovY = glm::radians(m_aimCam.baseFov);
            updateChaseCamera(a);
        }
    }
    applyTimeOfDay(); // the sun (or moon) and the sky at this hour
    m_cloudRenderer->prepare(m_renderSettings, m_cloudSettings); // cloud shadows, before the scene is lit
    // This frame's lamps: sprites for every distance, point lights for what they light up close.
    const float renderAlpha = m_paused ? 1.0f : static_cast<float>(alpha);
    m_renderAlpha = renderAlpha;
    const double lightTime = glfwGetTime();
    m_frameSprites.clear();
    m_frameLights.assign(m_lights.begin(), m_lights.end());
    if (m_runwayLightsOn && m_runway && m_terrain) m_runwayLights.emit(lightTime, m_frameSprites, &m_frameLights);
    if (m_plane) m_navLights.emit(*m_plane, renderAlpha, lightTime, m_frameSprites, m_frameLights);
    m_multiplayer.emitLights(renderAlpha, lightTime, m_frameSprites, m_frameLights);
    m_combat.emitLights(renderAlpha, lightTime, m_frameSprites, m_frameLights); // tracers, muzzle flashes, bots' lights

    m_cloudRenderer->setGpuTimer(m_renderSettings.gpuTimers);
    m_voxelRenderer->render(m_scene->objects(), m_frameLights, m_camera, window().aspectRatio(), m_renderSettings,
                            renderAlpha); // clouds included (setClouds)
    const unsigned cloudT = m_cloudRenderer->transmittanceTexture();
    for (auto pass : {voxel::LightSpriteRenderer::kFar, voxel::LightSpriteRenderer::kNear})
        m_lightSprites->render(pass, m_frameSprites, m_camera, window().aspectRatio(), m_renderSettings,
                               m_lightSpriteSettings, m_voxelRenderer->depthTexture(), window().framebufferSize(), cloudT);
    m_lensFlare->render(m_camera, window().aspectRatio(), m_renderSettings, m_lensFlareSettings,
                        m_voxelRenderer->depthTexture(), m_cloudRenderer->transmittanceTexture(), window().framebufferSize());
    m_cpuRenderMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    m_frameRow.renderMs = m_cpuRenderMs;
    m_frameRow.render = m_voxelRenderer->stats();
    m_frameRow.features = profileFeatureBits();
    m_frameRow.valid = true;
    if (!m_screenshotPath.empty() && m_profileStart > 0.0 && glfwGetTime() - m_profileStart >= m_screenshotTime) {
        if (m_screenshotWithHud && !m_screenshotAB) {
            // taken in onFrameEnd, after the UI
        } else if (!m_screenshotAB) {
            saveScreenshot(m_screenshotPath); // before ImGui, so the panel isn't in it
            m_screenshotPath.clear();
        } else {
            // The same frame twice with physics paused: empty-space skipping on (stage 3), then off (stage 6).
            m_paused = true;
            const std::string base = m_screenshotPath.substr(0, m_screenshotPath.rfind('.'));
            const bool onOff = m_screenshotAB >= 3;
            if (m_abStage == 3) saveScreenshot(base + (onOff ? "_on.bmp" : "_skip.bmp"));
            if (m_abStage == 6) {
                saveScreenshot(base + (onOff ? "_off.bmp" : "_noskip.bmp"));
                m_screenshotPath.clear();
                m_abStage = -1;
            }
            ++m_abStage;
        }
    }
}

// 24-bit BMP of the current framebuffer (bottom-up rows, like glReadPixels).
void SandboxApp::saveScreenshot(const std::string& path) {
    const glm::ivec2 fb = window().framebufferSize();
    const int stride = (fb.x * 3 + 3) & ~3;
    std::vector<uint8_t> pixels(size_t(stride) * fb.y);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, fb.x, fb.y, GL_BGR, GL_UNSIGNED_BYTE, pixels.data());
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) { voxel::log::error("Cannot write ", path); return; }
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    const uint32_t dataSize = uint32_t(pixels.size());
    std::fwrite("BM", 1, 2, f);
    u32(54 + dataSize); u32(0); u32(54);
    u32(40); u32(uint32_t(fb.x)); u32(uint32_t(fb.y)); u16(1); u16(24); u32(0); u32(dataSize); u32(2835); u32(2835); u32(0); u32(0);
    std::fwrite(pixels.data(), 1, pixels.size(), f);
    std::fclose(f);
    voxel::log::info("Screenshot saved to ", path);
}

void SandboxApp::onFrameEnd() {
    if (m_screenshotWithHud && !m_screenshotAB && !m_screenshotPath.empty() && m_profileStart > 0.0 &&
        glfwGetTime() - m_profileStart >= m_screenshotTime) {
        saveScreenshot(m_screenshotPath);
        m_screenshotPath.clear();
    }
}

void SandboxApp::onImGui() {
    // While playing (cursor captured) the game owns the keyboard: drop the panels' keyboard focus.
    // ImGui focuses the Debug window at startup, and with keyboard navigation on it then swallowed
    // every key (no roll, rudder, throttle or flaps) and would navigate the panel with arrows/Space.
    if (window().cursorCaptured() && !ImGui::GetIO().WantTextInput) ImGui::SetWindowFocus(nullptr);
    // Crosshair while mouse-looking. ImGui draw calls must happen inside the ImGui frame (onImGui), not onRender.
    if (window().cursorCaptured() && !(m_plane && !m_flyCamera && m_mouseAim)) {
        auto* dl = ImGui::GetBackgroundDrawList();
        ImVec2 c = ImGui::GetMainViewport()->GetCenter();
        dl->AddCircle(c, 3.0f, IM_COL32(255, 255, 255, 200), 12, 1.5f);
    } else if (m_plane && !m_flyCamera) {
        // Where MMB targets: the view center (a faint mark; brighter while looking around with C).
        auto* dl = ImGui::GetBackgroundDrawList();
        const ImVec2 c = ImGui::GetMainViewport()->GetCenter();
        const ImU32 col = m_freeLook ? IM_COL32(255, 255, 255, 200) : IM_COL32(255, 255, 255, 90);
        for (int i = 0; i < 4; ++i) { // four short ticks around the center
            const float a = 0.785398f + 1.570796f * float(i), s = std::sin(a), co = std::cos(a);
            dl->AddLine(ImVec2(c.x + co * 5.0f, c.y + s * 5.0f), ImVec2(c.x + co * 10.0f, c.y + s * 10.0f), col, 1.5f);
        }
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

    drawAimMarkers();
    airplaneHud();
    if (!m_showDebug) return;

    ImGui::SetNextWindowPos({10, 10}, ImGuiCond_FirstUseEver);
    ImGui::Begin("Debug (F1)", &m_showDebug, ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::Text("%.0f fps  (%.2f ms)", m_fpsSmoothed, 1000.0f / (m_fpsSmoothed > 0 ? m_fpsSmoothed : 1.0f));
    const auto& stats = m_voxelRenderer->stats();
    ImGui::Text("Objects drawn: %d   Uploaded: %.1f KB", stats.objectsDrawn, stats.bytesUploaded / 1024.0f);

    bool vsync = window().vsync();
    if (ImGui::Checkbox("VSync", &vsync)) window().setVSync(vsync);
    profilerUI();

    ImGui::SeparatorText("Airplane");
    if (m_plane && m_airplane) {
        ImGui::Text("Mass %.0f kg   Thrust %.0f N   Lift %.0f N   Air %.3f kg/m3", m_scene->physics().mass(m_plane->physicsBody),
                    m_airplane->telemetry().thrust, m_airplane->telemetry().lift, m_airplane->telemetry().airDensity);
    } else {
        ImGui::TextUnformatted("No airplane (G spawns one in the air, H on the runway)");
    }
    if (ImGui::Button("Spawn on runway (H)")) {
        if (m_runway && m_terrain) spawnOnRunway();
        else buildScene();
    }
    ImGui::SameLine();
    if (ImGui::Button("Spawn in the air (G)")) spawnInAir();
    bool fly = m_flyCamera;
    if (ImGui::Checkbox("Free fly camera (V, debug)", &fly)) setFlyCamera(fly);
    ImGui::SameLine();
    if (ImGui::Checkbox("Mouse aim (M)", &m_mouseAim) && m_mouseAim && m_plane) setAimDirection(m_plane->rotation * glm::vec3(0, 0, -1));
    if (m_mouseAim) {
        float sens = m_mouseSensitivity * 1000.0f;
        if (ImGui::SliderFloat("Mouse sensitivity", &sens, 0.5f, 6.0f, "%.1f mrad/px")) m_mouseSensitivity = sens / 1000.0f;
        ImGui::SliderFloat("View follows aim", &m_aimCam.lagRate, 4.0f, 60.0f, "%.0f /s");
        ImGui::SliderFloat("Instructor max G", &m_aimPilot.gains.maxG, 2.0f, 8.0f, "%.1f");
        ImGui::SliderFloat("Camera spring", &m_aimCam.spring, 2.0f, 15.0f, "%.1f");
        ImGui::SliderFloat("Camera bank", &m_aimCam.bankFollow, 0.0f, 0.4f, "%.2f");
        ImGui::SliderFloat("Speed FOV", &m_aimCam.speedFov, 0.0f, 20.0f, "%.0f deg");
        ImGui::SliderFloat("Camera shake", &m_aimCam.shakeScale, 0.0f, 2.0f, "%.1f");
    }
    ImGui::Checkbox("Keyboard assist", &m_keyAssist);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Keyboard flying: the instructor holds the bank and the climb when you let go and never\n"
                          "stalls or over-Gs. Off: the keys move the bare stick (eased in and out).");
    ImGui::SameLine();
    ImGui::Checkbox("Keyboard camera banks", &m_chaseFollowBank);
    ImGui::SliderFloat("Chase distance", &m_chaseDistance, 6.0f, 80.0f, "%.0f m");
    m_hud.settingsUi();
    if (m_airplane) {
        ImGui::Checkbox("Crash damage", &m_airplane->crashDamage);
        ImGui::SameLine();
        ImGui::Checkbox("Test autopilot", &m_autopilot);
    }

    ImGui::SeparatorText("Combat");
    m_combat.ui();

    ImGui::SeparatorText("Camera");
    ImGui::Text("Pos: %.1f %.1f %.1f", m_camera.position.x, m_camera.position.y, m_camera.position.z);
    ImGui::SliderFloat("Speed", &m_cameraController.speed, 0.5f, 100.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    float fovDeg = glm::degrees(m_camera.fovY);
    if (ImGui::SliderFloat("FOV", &fovDeg, 30.0f, 110.0f)) m_camera.fovY = glm::radians(m_aimCam.baseFov = fovDeg);

    ImGui::SeparatorText("Time of day");
    timeOfDayUi();

    ImGui::SeparatorText("Rendering");
    if (ImGui::SliderFloat3("Sun dir", &m_renderSettings.sunDirection.x, -1.0f, 1.0f)) {
        if (glm::length(m_renderSettings.sunDirection) < 1e-3f) m_renderSettings.sunDirection = {0, 1, 0};
        m_renderSettings.sunDirection = glm::normalize(m_renderSettings.sunDirection);
        m_sunFromClock = false; // the slider's sun now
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
    ImGui::Checkbox("SSAO half res", &m_renderSettings.ssaoHalfRes);
    ImGui::SameLine();
    ImGui::Checkbox("SSAO temporal", &m_renderSettings.ssaoTemporal);
    if (m_renderSettings.ssaoTemporal) ImGui::SliderFloat("SSAO new per frame", &m_renderSettings.ssaoTemporalBlend, 0.05f, 1.0f, "%.2f");
    ImGui::Checkbox("Coarse terrain shadows (cascades 1+)", &m_renderSettings.coarseTerrainShadows);
    if (m_renderSettings.coarseTerrainShadows)
        ImGui::SliderFloat("Coarse caster offset (far voxels)", &m_renderSettings.coarseShadowBias, 0.0f, 4.0f, "%.2f");
    static const int kSizes[] = {1024, 2048, 4096, 8192};
    int sizeIdx = 0;
    while (sizeIdx < 3 && kSizes[sizeIdx] < m_renderSettings.shadowMapSize) ++sizeIdx;
    if (ImGui::Combo("Shadow map (per cascade)", &sizeIdx, "1024\0" "2048\0" "4096\0" "8192\0")) m_renderSettings.shadowMapSize = kSizes[sizeIdx];
    ImGui::SliderFloat("Exposure", &m_renderSettings.exposure, 0.1f, 3.0f);
    ImGui::SliderFloat("Fog", &m_renderSettings.fogDensity, 0.0f, 0.01f, "%.5f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Fog height falloff", &m_renderSettings.fogHeightFalloff, 0.0f, 0.05f, "%.4f", ImGuiSliderFlags_Logarithmic);
    if (ImGui::ColorEdit3("Sun color", &m_renderSettings.sunColor.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float))
        m_sunFromClock = false;
    if (ImGui::ColorEdit3("Sky color", &m_renderSettings.skyColor.x, ImGuiColorEditFlags_Float)) m_sunFromClock = false;

    cloudsUi();
    lightsUi();
    lensFlareUi();
    m_multiplayer.ui(*m_scene);

    ImGui::SeparatorText("Point lights");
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
    ImGui::TextUnformatted("Airplane: Mouse: turn the view, the plane flies where you look (the circle)  |  C (hold): look around\n"
                           "Shift/Ctrl throttle  |  W/S, A/D, Q/E fly pitch, roll, rudder (let go: back to the aim)\n"
                           "A/D roll: the bank stays (inverted too) until you move the aim away  |  S+A/D: barrel roll\n"
                           "B or Space: brakes  |  F: flaps  |  M: keyboard flying (let go: it holds bank and climb) / mouse aim\n"
                           "LMB: fire guns (put the aim on the lead pipper)  |  MMB or T: lock the airplane nearest the aim (again: next)  |  K: add a bot\n"
                           "G: spawn in the air  |  H: back to the runway  |  V: free fly camera (debug)\n"
                           "Fly camera: Mouse: look  |  WASD: move  |  Q/E: down/up\n"
                           "Tab: free the cursor for the panels (then hold RMB to look)\n"
                           "Shift: fast  |  Scroll (while looking): speed\n"
                           "LMB: blast (crosshair while looking)  |  F: throw crate\n"
                           "P: pause physics  |  R: rebuild scene  |  Esc: quit");
    ImGui::End();

    if (m_showImGuiDemo) ImGui::ShowDemoWindow(&m_showImGuiDemo);
}

void SandboxApp::lightsUi() {
    ImGui::SeparatorText("Lights from afar");
    voxel::LightSpriteSettings& l = m_lightSpriteSettings;
    ImGui::Checkbox("Light sprites", &l.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Bloom", &l.bloom);
    ImGui::SameLine();
    ImGui::Checkbox("Runway lights", &m_runwayLightsOn);
    ImGui::Checkbox("Nav lights", &m_navLights.navigation);
    ImGui::SameLine();
    ImGui::Checkbox("Strobes", &m_navLights.strobes);
    ImGui::Text("Sprites: %d", m_lightSprites->spritesDrawn());
    ImGui::SliderFloat("Sprite brightness", &l.intensityScale, 0.05f, 20.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Daylight dimming", &l.daylightDim, 0.0f, 50.0f);
    ImGui::SliderFloat("Fog on lights", &l.fogPenetration, 0.0f, 1.0f);
    ImGui::SliderFloat("Min radius (px)", &l.minPixelRadius, 0.3f, 3.0f);
    ImGui::SliderFloat("Bloom strength", &l.bloomStrength, 0.0f, 2.0f);
    ImGui::SliderFloat("Bloom radius", &l.bloomRadius, 0.5f, 3.0f);
    ImGui::SliderFloat("Bloom falloff", &l.bloomFalloff, 0.1f, 1.0f);
    ImGui::SliderFloat("After-cloud distance (m)", &l.nearSplit, 10.0f, 3000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
}

void SandboxApp::lensFlareUi() {
    ImGui::SeparatorText("Sun lens flare");
    voxel::LensFlareSettings& f = m_lensFlareSettings;
    ImGui::Checkbox("Lens flare", &f.enabled);
    ImGui::SameLine();
    ImGui::Text("elements: %d", m_lensFlare->elementsDrawn());
    ImGui::SliderFloat("Flare intensity", &f.intensity, 0.0f, 4.0f);
    ImGui::SliderFloat("Veiling glare", &f.glare, 0.0f, 0.3f);
    ImGui::SliderFloat("Glare falloff", &f.glareFalloff, 0.0f, 8.0f);
    ImGui::SliderFloat("Chromatic fringe", &f.chromatic, 0.0f, 1.5f);
    ImGui::SliderFloat("Occlusion radius", &f.occlusionRadius, 0.002f, 0.05f, "%.3f");
    ImGui::SliderFloat("Response time (s)", &f.responseTime, 0.0f, 0.5f);
    ImGui::SliderFloat("Edge fade start", &f.edgeFade, 0.0f, 1.0f);
    if (ImGui::TreeNode("Elements")) {
        static const char* kShapes[] = {"Glow", "Disc", "Ring", "Polygon", "Starburst", "Streak", "Halo"};
        for (size_t i = 0; i < f.elements.size(); ++i) {
            voxel::FlareElement& e = f.elements[i];
            ImGui::PushID(int(i));
            ImGui::Text("%zu %s", i, kShapes[std::clamp(int(e.shape), 0, 6)]);
            ImGui::SliderFloat("position", &e.position, -0.5f, 2.0f);
            ImGui::SliderFloat("size", &e.size, 0.002f, 0.8f, "%.3f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat("intensity", &e.intensity, 0.0f, 1.0f);
            ImGui::ColorEdit3("color", &e.color.x);
            ImGui::PopID();
        }
        if (ImGui::Button("Reset look")) f = game::sunLensFlare();
        ImGui::TreePop();
    }
}

void SandboxApp::cloudsUi() {
    ImGui::SeparatorText("Clouds");
    voxel::CloudSettings& c = m_cloudSettings;
    ImGui::Checkbox("Clouds", &c.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Face shading", &c.faceShading);
    ImGui::SameLine();
    if (m_renderSettings.gpuTimers) ImGui::Text("GPU %.2f ms", m_cloudRenderer->gpuMs());
    else ImGui::TextDisabled("(GPU timers off)");
    ImGui::Checkbox("Cloud shadows", &c.shadows);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(150.0f);
    ImGui::SliderFloat("Shadow strength", &c.shadowStrength, 0.0f, 1.0f);
    int weather = int(m_weather);
    if (ImGui::Combo("Weather", &weather, game::kWeatherNames, IM_ARRAYSIZE(game::kWeatherNames))) {
        m_weather = game::Weather(weather);
        game::applyWeather(c, m_weather);
    }
    static const char* kNames[] = {"Stratus (low sheet)", "Cumulus", "Cirrus (high streaks)", "Storm (one cumulonimbus)"};
    bool edited = false;
    for (int i = 0; i < voxel::kCloudLayerCount; ++i) {
        voxel::CloudLayerSettings& L = c.layer(i);
        ImGui::PushID(i);
        edited |= ImGui::Checkbox("##on", &L.enabled);
        ImGui::SameLine();
        if (ImGui::TreeNode(kNames[i])) {
            edited |= ImGui::SliderFloat(i == voxel::kCloudStorm ? "Size" : "Coverage", &L.coverage, 0.0f, 1.0f);
            if (i == voxel::kCloudStorm) edited |= ImGui::DragFloat2("Center x, z (m)", &c.stormCenter.x, 10.0f);
            edited |= ImGui::SliderFloat("Density", &L.density, 0.0005f, 0.2f, "%.4f", ImGuiSliderFlags_Logarithmic);
            edited |= ImGui::SliderFloat("Base (m)", &L.baseHeight, 100.0f, 12000.0f, "%.0f");
            edited |= ImGui::SliderFloat("Voxel (m)", &L.voxelSize, 5.0f, 150.0f, "%.1f");
            if (i != voxel::kCloudStorm) edited |= ImGui::SliderFloat("Wind scale", &L.windScale, 0.0f, 5.0f);
            edited |= ImGui::SliderFloat("Seed", &L.seed, 0.0f, 100.0f, "%.0f");
            const int w = voxel::CloudRenderer::kGridXZ[i], h = voxel::CloudRenderer::kGridY[i];
            ImGui::Text("%d x %d x %d voxels = %.1f km wide%s, %.0f m thick", w, h, w, w * L.voxelSize / 1000.0f,
                        voxel::CloudRenderer::kTiled[i] ? " (repeats)" : "", h * L.voxelSize);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (edited) m_weather = game::Weather::Custom;
    ImGui::SliderFloat2("Wind (m/s)", &c.wind.x, -50.0f, 50.0f, "%.1f");
    ImGui::SliderFloat("Cloud ambient", &c.ambient, 0.0f, 3.0f);
    ImGui::SliderFloat("Silver lining", &c.silverLining, 0.0f, 1.0f);
    ImGui::SliderFloat("Cloud distance (m)", &c.maxDistance, 2000.0f, 60000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderInt("Cloud resolution 1/", &c.resolutionDiv, 1, 4);
}
