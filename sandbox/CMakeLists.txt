add_executable(sandbox src/main.cpp src/SandboxApp.cpp src/FighterHud.cpp src/MouseAimPilot.cpp)
target_link_libraries(sandbox PRIVATE Voxel::Engine)

# Assets are read straight from the source tree during development,
# so shader edits are picked up by hot reload without a rebuild.
target_compile_definitions(sandbox PRIVATE SANDBOX_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")

if(MSVC)
    target_compile_options(sandbox PRIVATE /W4 /utf-8)
    set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT sandbox)
else()
    target_compile_options(sandbox PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Headless flight-model checks (no window): build/<preset>/sandbox/flighttest [trim|takeoff|stall|roll|damage]
add_executable(flighttest tools/FlightTest.cpp src/MouseAimPilot.cpp)
target_link_libraries(flighttest PRIVATE Voxel::Engine)
