# Gameplay code (vehicles, world content, weather, pilots), shared by the game and its tools.
# The engine (Voxel::Engine) only provides capabilities; everything game-specific lives here.
add_library(game STATIC
    src/vehicles/Airplane.cpp
    src/vehicles/NavLights.cpp
    src/world/RunwayLights.cpp
    src/world/Weather.cpp
    src/world/DayCycle.cpp
    src/world/SunFlare.cpp
    src/world/NaturalTerrain.cpp
    src/world/WorldLayout.cpp
    src/world/Effects.cpp
    src/net/Multiplayer.cpp
    src/net/FlightCheck.cpp
    src/combat/Ballistics.cpp
    src/combat/Guns.cpp
    src/combat/BotPilot.cpp
    src/combat/Combat.cpp
    src/MouseAimPilot.cpp)
target_include_directories(game PUBLIC src)
target_link_libraries(game PUBLIC Voxel::Engine)

add_executable(sandbox src/main.cpp src/SandboxApp.cpp src/FighterHud.cpp)
target_link_libraries(sandbox PRIVATE game)

# Assets are read straight from the source tree during development,
# so shader edits are picked up by hot reload without a rebuild.
target_compile_definitions(sandbox PRIVATE SANDBOX_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
# Generated maps are cached in the build folder (one file per map settings; see loadOrGenerateNaturalTerrain).
target_compile_definitions(sandbox PRIVATE SANDBOX_CACHE_DIR="${CMAKE_BINARY_DIR}/cache")

if(MSVC)
    target_compile_options(game PRIVATE /W4 /utf-8)
    target_compile_options(sandbox PRIVATE /W4 /utf-8)
    set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT sandbox)
else()
    target_compile_options(game PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(sandbox PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Headless flight-model checks (no window): build/<preset>/sandbox/flighttest [trim|takeoff|stall|roll|damage|aim|turn|climb]
add_executable(flighttest tools/FlightTest.cpp)
target_link_libraries(flighttest PRIVATE game)
if(MSVC)
    target_compile_options(flighttest PRIVATE /utf-8)
endif()

# Headless world check: build/<preset>/sandbox/mappreview [size_m] [out.ppm] [seed] (top-down picture
# of a generated map, plus a save/load round trip); mappreview --load file.terrain [out.ppm]
add_executable(mappreview tools/MapPreview.cpp)
target_link_libraries(mappreview PRIVATE game)

# Headless networking check on loopback with simulated loss/latency: build/<preset>/sandbox/nettest [loss] [latency_ms] [jitter_ms]
add_executable(nettest tools/NetTest.cpp)
target_link_libraries(nettest PRIVATE Voxel::Engine)
