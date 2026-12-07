# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)

project(ShaderBallPreview
    VERSION 0.0.1
    DESCRIPTION "Lightweight GPU shader-ball preview generator for PBR texture sets"
    HOMEPAGE_URL "https://github.com/example/ShaderBallPreview"
    LANGUAGES CXX)

# ---------------------------------------------------------------- global config
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

option(SBP_BUILD_CLI      "Build the sbp command-line tool"      ON)
option(SBP_BUILD_PYTHON   "Build the pybind11 Python module"     OFF)
option(SBP_BUILD_MCP      "Build the MCP stdio server"           OFF)
option(SBP_BUILD_TESTS    "Build unit and integration tests"      ON)
option(SBP_BUILD_BENCH    "Build micro benchmarks"                OFF)
option(SBP_ENABLE_VULKAN  "Enable the Vulkan/MoltenVK backend"    OFF)
option(SBP_WITH_EXR       "Decode EXR textures when OpenEXR is found" ON)
option(SBP_WERROR         "Treat warnings as errors"              OFF)

# ---------------------------------------------------------------- git revision
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE SBP_GIT_SHA
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
endif()
if(NOT SBP_GIT_SHA)
    set(SBP_GIT_SHA "unknown")
endif()
message(STATUS "${PROJECT_NAME}: git sha = ${SBP_GIT_SHA}")

# ---------------------------------------------------------------- optional EXR
# OpenEXR is the only decoder that handles DWAA/DWAB, which is what Poly Haven and
# most DCC exports use for normal/roughness/displacement maps. It is optional:
# without it the tool still builds, and EXR bindings are reported unreadable.
set(SBP_EXR_SOURCES "")
set(SBP_HAVE_OPENEXR OFF)
if(SBP_WITH_EXR)
    # Local dependency drop (out/ is ignored by git) is searched first; users with
    # a system OpenEXR (brew/vcpkg/apt) resolve it through their normal prefix.
    list(PREPEND CMAKE_PREFIX_PATH "${PROJECT_SOURCE_DIR}/out/deps/openexr")
    find_package(OpenEXR 3.0 QUIET)
    if(OpenEXR_FOUND)
        set(SBP_HAVE_OPENEXR ON)
        list(APPEND SBP_EXR_SOURCES src/render/exr_io.cpp)
        message(STATUS "EXR decoding: enabled (OpenEXR ${OpenEXR_VERSION})")
    else()
        message(STATUS "EXR decoding: disabled (OpenEXR not found; see docs/USAGE.md)")
    endif()
endif()

# ---------------------------------------------------------------- core library
find_package(Threads REQUIRED)

add_library(sbp_core STATIC
    src/core/api.cpp
    src/core/log.cpp
    src/core/version.cpp
    src/pbr/detector.cpp
    src/pbr/material.cpp
    src/pbr/profile.cpp
    src/pbr/serializer.cpp
    src/render/backend_registry.cpp
    src/render/cpu_backend.cpp
    src/render/image_io.cpp
    src/batch/batch.cpp
    ${SBP_EXR_SOURCES}
)

target_include_directories(sbp_core
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
           $<INSTALL_INTERFACE:include>
    PRIVATE ${PROJECT_SOURCE_DIR}/third_party)

# Vendored single-header libraries: SYSTEM so their warnings never gate our build.
target_include_directories(sbp_core SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/third_party/stb)

target_compile_definitions(sbp_core
    PUBLIC SBP_GIT_SHA="${SBP_GIT_SHA}"
    PRIVATE SBP_PROFILES_DIR="${PROJECT_SOURCE_DIR}/profiles")

target_link_libraries(sbp_core PUBLIC Threads::Threads)

if(SBP_HAVE_OPENEXR)
    target_link_libraries(sbp_core PRIVATE OpenEXR::OpenEXR)
    target_compile_definitions(sbp_core PUBLIC SBP_HAVE_OPENEXR=1)
endif()

if(MSVC)
    target_compile_options(sbp_core PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    if(SBP_WERROR)
        target_compile_options(sbp_core PRIVATE /WX)
    endif()
else()
    target_compile_options(sbp_core PRIVATE -Wall -Wextra -Wpedantic
                                             -Wshadow -Wconversion -Wsign-conversion)
    if(SBP_WERROR)
        target_compile_options(sbp_core PRIVATE -Werror)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(sbp_core PRIVATE -fno-omit-frame-pointer)
    endif()
endif()

# ---------------------------------------------------------------- CLI
if(SBP_BUILD_CLI)
    add_executable(sbp src/cli/main.cpp)
    target_include_directories(sbp PRIVATE ${PROJECT_SOURCE_DIR}/third_party)
    target_link_libraries(sbp PRIVATE sbp_core)
    set_target_properties(sbp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

# ---------------------------------------------------------------- tests
if(SBP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------- benchmark
if(SBP_BUILD_BENCH)
    add_subdirectory(bench)
endif()

# ---------------------------------------------------------------- python
if(SBP_BUILD_PYTHON)
    add_subdirectory(bindings/python)
endif()

# ---------------------------------------------------------------- mcp
if(SBP_BUILD_MCP)
    add_subdirectory(src/mcp)
endif()
