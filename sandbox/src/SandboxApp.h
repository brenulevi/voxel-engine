#pragma once
#include "FighterHud.h"
#include "MouseAimPilot.h"
#include "combat/Combat.h"
#include "net/Multiplayer.h"
#include "voxel/core/Application.h"
#include "voxel/render/Camera.h"
#include "voxel/render/CloudRenderer.h"
#include "voxel/render/LensFlare.h"
#include "voxel/render/LightSprites.h"
#include "voxel/render/Shader.h"
#include "voxel/render/VoxelRenderer.h"
#include "vehicles/Airplane.h"
#include "vehicles/NavLights.h"
#include "world/DayCycle.h"
#include "world/Effects.h"
#include "world/RunwayLights.h"
#include "world/SunFlare.h"
#include "world/Weather.h"
#include "voxel/world/Scene.h"
#include "voxel/world/Terrain.h"
#include <atomic>
#include <chrono>
#include <fstream>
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
    void onFrameEnd() override;

private:
    void buildScene();
    void loadVoxModels();
    void reloadShaders();
    void explodeAtCursor();
    int blast(glm::vec3 at, float radius, float strength); // scene explode + fire/smoke/splash
    void throwCrate();
    int multiplayerSlot() const; // 0 offline / host, else the player number: where to spawn
    void placeLightAtCursor();
    void setNight(bool night); // jumps the day clock to night or day (host or offline only)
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

    // --- Player airplane ------------------------------------------------------------
    // The player is the airplane: it is spawned with every scene (on the runway once the terrain
    // map is ready). V switches to the free fly camera, a debug mode.
    void spawnAirplane(glm::vec3 position, glm::quat rotation, float speed, float throttle);
    void spawnOnRunway();
    void spawnInAir();
    void updateAirplaneControls(float dt);
    bool gameHasKeyboard();
    void updateChaseCamera(float alpha);
    void setFlyCamera(bool fly);
    void airplaneHud();
    FighterHud m_hud;
    bool m_screenshotWithHud = false; // PROFILE_SCREENSHOT_HUD=1: the screenshot is taken after the UI is drawn
    float groundHeight(float x, float z) const;
    std::unique_ptr<game::Airplane> m_airplane;
    voxel::VoxelObject* m_plane = nullptr; // owned by the scene; null when there is none
    bool m_flyCamera = false;              // debug: free camera instead of the chase camera
    std::optional<game::Runway> m_runway;
    glm::quat m_chaseRotation{1.0f, 0.0f, 0.0f, 0.0f};
    bool m_chaseInit = false;
    bool m_chaseFollowBank = true;
    float m_chaseDistance = 14.0f;
    float m_orbitYaw = 0.0f, m_orbitPitch = 0.0f; // mouse look around the airplane
    double m_lastOrbitInput = 0.0;
    double m_frameDt = 1.0 / 60.0;
    bool m_autopilot = false; // test pilot for unattended runs (PLANE_AUTO=1)
    // PLANE_SPAWN="x,y,z,headingDeg,speed": start the airplane in the air there once the map is
    // ready; the test pilot then holds that height (low passes over water for the spray).
    std::optional<glm::vec4> m_planeSpawn;
    float m_planeSpawnSpeed = 60.0f;
    float m_holdAltitude = -1e6f; // PLANE_SPAWN height the test pilot holds (-1e6: none)
    uint32_t m_planeSerial = 0;   // counts the player's airplanes (a respawn is a new one for the multiplayer)

    // Guns, bots and targets (combat/Combat.h). LMB fires, MMB or T locks the airplane nearest the
    // view center (the aim; again: the next one), K adds a bot.
    // BOTS=n starts with n bots, BOT_SKILL=0..1, BOT_PASSIVE=1 (target drones), BOT_DISTANCE=m (spawn
    // distance from the player); PLANE_GUNNER=1: the test pilot flies the gunsight
    // onto the target and fires (unattended runs, screenshots).
    game::Combat m_combat;
    game::Combat::World combatWorld();
    bool m_autoGunner = false;
    int m_autoGunnerMode = 0; // PLANE_GUNNER=2: just hold the trigger down
    void flyAutoGunner();
    float m_renderAlpha = 1.0f; // of the last onRender, for the HUD
    // Mouse aim (default), as in War Thunder: the mouse turns the camera, the aim is where it looks
    // (the circle at the screen center), and the airplane's instructor flies the nose there. The aim
    // has no limit: drag on and the airplane keeps turning, loops, comes round behind. Hold C to
    // look around without moving the aim. M switches to keyboard flying with the chase camera.
    bool m_mouseAim = true;
    glm::quat m_aimFrame{1.0f, 0.0f, 0.0f, 0.0f}; // the aim's frame: -Z where to fly, +Y the view's up
    float m_mouseSensitivity = 0.0022f;           // rad per pixel
    bool m_freeLook = false;
    // Keyboard flying: assisted (the instructor holds bank and climb, never stalls or over-Gs; see
    // MouseAimPilot::flyKeys) or the bare stick, eased in and out.
    bool m_keyAssist = true;
    game::AirplaneControls m_rawStick;
    // Mouse-aim camera state: it follows the aim with a little lag, trails the airplane on a spring
    // (it drifts on screen when it pulls or speeds up), banks a little with it, widens the view with
    // speed and shakes with G, stall buffet, ground roll and speed.
    struct AimCam {
        bool init = false;
        float roll = 0.0f, fov = 70.0f;
        glm::quat rot{1.0f, 0.0f, 0.0f, 0.0f}; // the view along the aim, before free look, bank roll and shake
        glm::vec3 anchor{0.0f}, anchorVel{0.0f};
        float shakeTime = 0.0f, shake = 0.0f;
        float lagRate = 20.0f;    // how fast the view follows the aim (1/s)
        float spring = 5.0f;      // how stiffly the camera follows the airplane (rad/s)
        float bankFollow = 0.12f; // fraction of the airplane's bank the camera rolls with
        float speedFov = 10.0f;   // degrees wider at high speed
        float shakeScale = 1.0f;
        float baseFov = 70.0f;    // degrees (the FOV slider)
    } m_aimCam;
    glm::vec3 aimDirection() const;
    void setAimDirection(glm::vec3 dir); // keeps the view's up where it can, else world up
    void moveAim(glm::vec2 mouseDelta);
    void levelAim(float dt);             // the horizon comes level again when the aim is not steep
    void flyPilot(float dt);             // stick and rudder for this fixed step (mouse aim or keys)
    MouseAimPilot m_aimPilot;
    game::AirplaneControls m_keyStick; // stick and rudder keys held this frame (-1, 0, 1; pitch + = pull)
    void updateAimCamera(float alpha);
    void drawAimMarkers();


    std::unique_ptr<voxel::VoxelRenderer> m_voxelRenderer;
    voxel::VoxelRenderSettings m_renderSettings;
    std::unique_ptr<voxel::CloudRenderer> m_cloudRenderer;
    voxel::CloudSettings m_cloudSettings;
    game::Weather m_weather = game::Weather::Fair;
    void cloudsUi();
    // Lights seen from afar (glowing sprites + bloom): runway lights and the airplane's
    // navigation lights. Each frame's sprites and point lights are gathered in onRender.
    std::unique_ptr<voxel::LightSpriteRenderer> m_lightSprites;
    voxel::LightSpriteSettings m_lightSpriteSettings;
    // The sun's lens flare (engine renderer, the game's look: world/SunFlare.h).
    std::unique_ptr<voxel::LensFlareRenderer> m_lensFlare;
    voxel::LensFlareSettings m_lensFlareSettings;
    void lensFlareUi();
    voxel::ParticleSystem m_particles; // voxel spray, splashes, debris, smoke (drawn by the renderer)
    game::Effects m_effects;           // where the game throws them
    game::RunwayLights m_runwayLights;
    game::NavLights m_navLights;
    game::Multiplayer m_multiplayer; // NET_HOST / NET_JOIN, or the Multiplayer panel
    bool m_runwayLightsOn = true;
    std::vector<voxel::LightSprite> m_frameSprites;
    std::vector<voxel::PointLight> m_frameLights; // m_lights + the lamps' near-field light
    void lightsUi();
    std::vector<voxel::PointLight> m_lights; // placed with L, cleared on rebuild
    voxel::PointLight m_newLight;            // template for the next placed light
    // Time of day (world/DayCycle.h): the multiplayer's day clock (the host's when online) lights the
    // world each frame. Unticking "Sun from the time of day" leaves the sun and sky to the sliders.
    game::SkyLight m_sky;
    bool m_sunFromClock = true;
    void applyTimeOfDay();
    void timeOfDayUi();
    std::unique_ptr<voxel::Scene> m_scene;
    // Terrain map (authored data, saved to .terrain files) and its streaming into the scene.
    std::shared_ptr<voxel::TerrainMap> m_map;
    std::unique_ptr<voxel::Terrain> m_terrain; // null when the flat test ground is used
    voxel::TerrainSettings m_terrainSettings;
    game::TerrainNoiseParams m_noiseParams;
    bool m_useTerrain = true;
    int m_mapSize = 20000;  // meters, for new maps
    float m_mapCell = 2.0f; // meters between height samples, for new maps (300 MB at 20 km)
    // Generating or loading a big map takes seconds, so it runs in the background.
    std::future<std::optional<voxel::TerrainMap>> m_mapJob;
    std::atomic<float> m_mapProgress{0.0f};
    std::atomic<bool> m_mapFromCache{false}; // the last new map came from the map cache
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
    bool m_freeCursor = false; // Tab: show the cursor for the panels (then hold RMB to look)

    float m_carveRadius = 0.6f;
    float m_throwSpeed = 25.0f;
    float m_blastStrength = 1.0f;
    const char* m_hoverMaterial = nullptr;
    int m_lastCarved = 0;
    bool m_showDebug = true;
    bool m_showImGuiDemo = false;
    float m_fpsSmoothed = 0.0f;

    // --- Profiling ------------------------------------------------------------
    // CPU timings in ms (last frame) are always measured; GPU timings need
    // m_renderSettings.gpuTimers ("GPU timers" in the debug panel). Environment variables, for
    // runs without input (any of them turns the GPU timers on):
    //   PROFILE_CAM="x,y,z,yawDeg,pitchDeg"  camera set every frame
    //   PROFILE_CAM_AGL=1        y in PROFILE_CAM is meters above the terrain at x, z
    //   PROFILE_LOG=1            one line a second: fps, frame ms, CPU/GPU timings, counts
    //   PROFILE_SHADOWS=0, PROFILE_SSAO=0, PROFILE_FAR_SHADOWS=0, PROFILE_LOD_DETAIL=1.0,
    //   PROFILE_VSYNC=0|1, PROFILE_EARLYZ=0, PROFILE_SHADOW_CACHE=0,
    //   PROFILE_SKIP=0 (empty-space skipping), PROFILE_SELF_SHADOWS=0, PROFILE_SHOW_NORMALS=1
    //                            override those settings at startup
    void readProfileEnv();
    void applyProfileCamera();
    void profileFrame(double dt); // accumulates, and logs once a second with PROFILE_LOG
    void profilerUI();
    void saveScreenshot(const std::string& path); // BMP; PROFILE_SCREENSHOT=path, PROFILE_SCREENSHOT_T=seconds (40)
    std::string m_screenshotPath;
    double m_screenshotTime = 40.0;
    int m_screenshotAB = 0; // PROFILE_SCREENSHOT_AB=1: pause, save <path>_skip.bmp and <path>_noskip.bmp (2: same
                            // two frames without changing the setting, as a control; 3: <path>_on/_off.bmp with
                            // the hidden far terrain cull + early terrain test; 4: same with the coarse depth pre-pass)
    // feature: as PROFILE_SCREENSHOT_AB (1, 3, 4), 5 streaming (tile work in the background, add/upload
    // budgets, prefetch), 6 coarse terrain shadows in cascades 1+, 7 half-res SSAO, 8 temporal SSAO,
    // 9 per-voxel AO, 10 far-cascade redraw interval (8 frames vs none)
    void setProfileFeature(int feature, bool on);
    int m_abStage = 0;
    double m_abElapsed = 0.0; // profile time when the A/B pictures started
    struct ProfileCam {
        glm::vec3 position{0.0f};
        float yawDeg = 0.0f, pitchDeg = 0.0f;
        bool aboveGround = false;
    };
    std::optional<ProfileCam> m_profileCam;
    std::optional<ProfileCam> m_profileCam2; // PROFILE_CAM2 / PROFILE_CAM2_T: teleport after that many seconds
    double m_profileCam2Time = 30.0;
    bool m_profileCam2Logged = false;
    std::optional<glm::vec4> m_profileBlast; // PROFILE_BLAST="x,z,radius,strength" / PROFILE_BLAST_T
    double m_profileBlastTime = 20.0;
    double m_profileSkipToggle = 0.0;        // PROFILE_SKIP_TOGGLE=seconds: alternate empty-space skipping on/off
    double m_profileTerrainCullToggle = 0.0; // PROFILE_TERRAIN_CULL_TOGGLE=seconds: same for the far terrain cull + early test
    double m_profileCoarseToggle = 0.0;      // PROFILE_COARSE_TOGGLE=seconds: same for the coarse depth pre-pass
    std::optional<glm::vec2> m_profileWalk;  // PROFILE_WALK="vx,vz": the profile camera moves at this speed (m/s)
    bool m_profileLog = false;
    float m_cpuTerrainMs = 0.0f, m_cpuPhysicsMs = 0.0f, m_cpuRenderMs = 0.0f;
    float m_physicsThisFrameMs = 0.0f;
    int m_physicsStepsThisFrame = 0, m_physicsSteps = 0;
    std::vector<double> m_profileSums; // per-second sums of the timings in profileFrame()
    int m_profileFrames = 0;
    double m_profileWindowStart = 0.0;
    double m_profileStart = 0.0;
    // PROFILE_TOGGLE="feature:seconds[,feature:seconds...]": features (setProfileFeature numbers) on,
    // off, on, ... in one run; the per-frame log records which were on.
    std::vector<std::pair<int, double>> m_profileToggles;
    // PROFILE_FRAMES=path: one CSV row per frame (frame time and what that frame did), for
    // percentiles and spikes. A frame's row is written when the next frame starts (that's when its
    // length is known).
    std::unique_ptr<std::ofstream> m_frameLog;
    struct FrameRow {
        bool valid = false;
        double t = 0.0;
        float physicsMs = 0.0f, terrainMs = 0.0f, renderMs = 0.0f;
        int physicsSteps = 0;
        voxel::Terrain::Stats terrain;
        voxel::VoxelRenderStats render;
        unsigned features = 0;
    } m_frameRow;
    unsigned profileFeatureBits() const;
    void writeFrameRow(double frameMs);
};
