add_library(voxel_engine STATIC
    src/core/Application.cpp
    src/world/TerrainStyle.cpp
    src/core/Window.cpp
    src/core/Input.cpp
    src/render/Shader.cpp
    src/render/Camera.cpp
    src/render/GLDebug.cpp
    src/render/VoxelRenderer.cpp
    src/render/CloudRenderer.cpp
    src/render/LightSprites.cpp
    src/render/LensFlare.cpp
    src/world/VoxelObject.cpp
    src/world/Scene.cpp
    src/world/Material.cpp
    src/world/VoxelConnectivity.cpp
    src/world/Noise.cpp
    src/world/TerrainMap.cpp
    src/world/Terrain.cpp
    src/world/Particles.cpp
    src/physics/PhysicsWorld.cpp
    src/net/Socket.cpp
    src/net/NetSession.cpp
    src/net/Crypto.cpp
    src/io/VoxFile.cpp
    src/ui/StrokeFont.cpp
    src/ui/VectorCanvas.cpp
    src/debug/ImGuiLayer.cpp)
add_library(Voxel::Engine ALIAS voxel_engine)

target_include_directories(voxel_engine PUBLIC include)
target_link_libraries(voxel_engine PUBLIC glad glfw glm::glm imgui Jolt)
if(WIN32)
    target_link_libraries(voxel_engine PUBLIC ws2_32)
endif()
# Multiplayer encryption (X25519, ChaCha20-Poly1305) uses OpenSSL's libcrypto: on Linux the
# libssl-dev package, on Windows e.g. vcpkg's openssl (set OPENSSL_ROOT_DIR if it isn't found).
find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)
target_link_libraries(voxel_engine PRIVATE OpenSSL::Crypto)
target_compile_definitions(voxel_engine PUBLIC
    GLFW_INCLUDE_NONE
    VOXEL_ENGINE_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    $<$<CONFIG:Debug>:VOXEL_DEBUG>)

if(MSVC)
    target_compile_options(voxel_engine PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(voxel_engine PRIVATE -Wall -Wextra -Wpedantic)
endif()
