cmake_minimum_required(VERSION 3.24)
project(VoxelEngine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(VOXEL_BUILD_SANDBOX "Build the sandbox test app" ON)

include(cmake/Dependencies.cmake)

add_subdirectory(engine)

if(VOXEL_BUILD_SANDBOX)
    add_subdirectory(sandbox)
endif()

# The game will live in game/ and link Voxel::Engine the same way sandbox does.
