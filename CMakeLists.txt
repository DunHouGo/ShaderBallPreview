# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)

project(ShaderBallPreview
    VERSION 0.1.2
    DESCRIPTION "Lightweight GPU shader-ball preview generator for PBR texture sets"
    HOMEPAGE_URL "https://github.com/DunHouGo/ShaderBallPreview"
    LANGUAGES CXX C)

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
configure_file(cmake/version.hpp.in "${PROJECT_BINARY_DIR}/include/sbp/version.hpp" @ONLY)

option(SBP_BUILD_CLI      "Build the sbp command-line tool"      ON)
option(SBP_BUILD_PYTHON   "Build the pybind11 Python module"     OFF)
option(SBP_BUILD_MCP      "Build the MCP stdio server"           OFF)
option(SBP_BUILD_TESTS    "Build unit and integration tests"      ON)
option(SBP_BUILD_GUI      "Build the interactive lighting editor (macOS/Windows)" ON)
option(SBP_BUILD_BENCH    "Build micro benchmarks"                OFF)
option(SBP_WITH_EXR       "Enable additional EXR decoding when OpenEXR is found" ON)
option(SBP_PACKAGE_PORTABLE "Enable the self-contained CLI/GUI ZIP package" OFF)
if(SBP_PACKAGE_PORTABLE)
    if(SBP_WITH_EXR OR NOT SBP_BUILD_CLI OR NOT SBP_BUILD_GUI OR NOT (APPLE OR WIN32))
        message(FATAL_ERROR "Portable packaging needs macOS/Windows, CLI and GUI enabled, and -DSBP_WITH_EXR=OFF")
    endif()
    if(WIN32)
        if(NOT MSVC)
            message(FATAL_ERROR "Portable Windows packaging requires an MSVC-compatible compiler")
        endif()
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
endif()
if(APPLE)
    option(SBP_ENABLE_METAL "Build the Metal compute backend (Apple GPUs)" ON)
else()
    set(SBP_ENABLE_METAL OFF)
endif()
# D3D12 needs the Windows SDK and the DirectX 12 runtime that ships with Windows
# 10/11, so the backend compiles the HLSL at startup instead of shipping a .cso.
if(WIN32)
    option(SBP_ENABLE_D3D12 "Build the Direct3D 12 compute backend (Windows GPUs)" ON)
else()
    set(SBP_ENABLE_D3D12 OFF)
endif()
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
# without it the built-in TinyEXR decoder still handles ZIP/PIZ and uncompressed files.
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
        message(STATUS "EXR decoding: TinyEXR only (OpenEXR not found; see docs/USAGE.md)")
    endif()
endif()

# ---------------------------------------------------------------- optional Metal
# The Metal backend is fake-free: it compiles the embedded MSL at startup, so the
# offline Metal toolchain component is not required to build or run.
set(SBP_METAL_SOURCES "")
set(SBP_HAVE_METAL OFF)
if(APPLE AND SBP_ENABLE_METAL)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 23)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

    set(SBP_METAL_GEN_DIR "${CMAKE_BINARY_DIR}/generated")
    set(SBP_METAL_SOURCE_HEADER "${SBP_METAL_GEN_DIR}/pbr_preview_source.h")
    add_custom_command(
        OUTPUT "${SBP_METAL_SOURCE_HEADER}"
        COMMAND ${CMAKE_COMMAND}
                "-DSBP_PARAMS_HEADER=${PROJECT_SOURCE_DIR}/shaders/metal/pbr_params.h"
                "-DSBP_KERNEL=${PROJECT_SOURCE_DIR}/shaders/metal/pbr_preview.metal"
                "-DOUTPUT=${SBP_METAL_SOURCE_HEADER}"
                -P "${PROJECT_SOURCE_DIR}/cmake/EmbedMetal.cmake"
        DEPENDS "${PROJECT_SOURCE_DIR}/shaders/metal/pbr_params.h"
                "${PROJECT_SOURCE_DIR}/shaders/metal/pbr_preview.metal"
                "${PROJECT_SOURCE_DIR}/cmake/EmbedMetal.cmake"
        COMMENT "Embedding Metal shader source"
        VERBATIM)

    list(APPEND SBP_METAL_SOURCES src/render/metal_backend.mm "${SBP_METAL_SOURCE_HEADER}")
    set(SBP_HAVE_METAL ON)
    message(STATUS "Metal backend: enabled (runtime shader compilation)")
endif()

# ---------------------------------------------------------------- optional D3D12
# Same contract as Metal: the kernel is embedded as text and compiled by
# D3DCompile on first use, so a build machine needs no fxc.exe and the install
# carries no shader blobs.
set(SBP_D3D12_SOURCES "")
set(SBP_HAVE_D3D12 OFF)
if(WIN32 AND SBP_ENABLE_D3D12)
    set(SBP_D3D12_GEN_DIR "${CMAKE_BINARY_DIR}/generated")
    set(SBP_D3D12_SOURCE_HEADER "${SBP_D3D12_GEN_DIR}/pbr_preview_hlsl.h")
    add_custom_command(
        OUTPUT "${SBP_D3D12_SOURCE_HEADER}"
        COMMAND ${CMAKE_COMMAND}
                "-DSBP_PARAMS_HEADER=${PROJECT_SOURCE_DIR}/shaders/metal/pbr_params.h"
                "-DSBP_KERNEL=${PROJECT_SOURCE_DIR}/shaders/hlsl/pbr_preview.hlsl"
                "-DOUTPUT=${SBP_D3D12_SOURCE_HEADER}"
                -P "${PROJECT_SOURCE_DIR}/cmake/EmbedHLSL.cmake"
        DEPENDS "${PROJECT_SOURCE_DIR}/shaders/metal/pbr_params.h"
                "${PROJECT_SOURCE_DIR}/shaders/hlsl/pbr_preview.hlsl"
                "${PROJECT_SOURCE_DIR}/cmake/EmbedHLSL.cmake"
        COMMENT "Embedding HLSL shader source"
        VERBATIM)

    list(APPEND SBP_D3D12_SOURCES src/render/d3d12_backend.cpp "${SBP_D3D12_SOURCE_HEADER}")
    set(SBP_HAVE_D3D12 ON)
    message(STATUS "Direct3D 12 backend: enabled (runtime shader compilation)")
endif()

# ---------------------------------------------------------------- libwebp encoder
# Only the lossless encoder is needed for .webp previews. This is the 53-source
# encoder-only subset of libwebp 1.3.2 described in third_party/libwebp/README.sbp.md.
# HAVE_CONFIG_H makes libwebp read our minimal src/webp/config.h, which leaves all
# WEBP_HAVE_* SIMD macros undefined so no *_sse2.c objects are required.
set(SBP_WEBP_DIR "${PROJECT_SOURCE_DIR}/third_party/libwebp")
set(SBP_WEBP_SOURCES
    src/enc/alpha_enc.c
    src/enc/analysis_enc.c
    src/enc/backward_references_cost_enc.c
    src/enc/backward_references_enc.c
    src/enc/config_enc.c
    src/enc/cost_enc.c
    src/enc/filter_enc.c
    src/enc/frame_enc.c
    src/enc/histogram_enc.c
    src/enc/iterator_enc.c
    src/enc/near_lossless_enc.c
    src/enc/picture_csp_enc.c
    src/enc/picture_enc.c
    src/enc/picture_psnr_enc.c
    src/enc/picture_rescale_enc.c
    src/enc/picture_tools_enc.c
    src/enc/predictor_enc.c
    src/enc/quant_enc.c
    src/enc/syntax_enc.c
    src/enc/token_enc.c
    src/enc/tree_enc.c
    src/enc/vp8l_enc.c
    src/enc/webp_enc.c
    src/dsp/alpha_processing.c
    src/dsp/cpu.c
    src/dsp/dec.c
    src/dsp/dec_clip_tables.c
    src/dsp/filters.c
    src/dsp/lossless.c
    src/dsp/rescaler.c
    src/dsp/upsampling.c
    src/dsp/yuv.c
    src/dsp/cost.c
    src/dsp/enc.c
    src/dsp/lossless_enc.c
    src/dsp/ssim.c
    src/utils/bit_reader_utils.c
    src/utils/color_cache_utils.c
    src/utils/filters_utils.c
    src/utils/huffman_utils.c
    src/utils/quant_levels_dec_utils.c
    src/utils/rescaler_utils.c
    src/utils/random_utils.c
    src/utils/thread_utils.c
    src/utils/utils.c
    src/utils/bit_writer_utils.c
    src/utils/huffman_encode_utils.c
    src/utils/quant_levels_utils.c
    sharpyuv/sharpyuv.c
    sharpyuv/sharpyuv_cpu.c
    sharpyuv/sharpyuv_csp.c
    sharpyuv/sharpyuv_dsp.c
    sharpyuv/sharpyuv_gamma.c
)
list(TRANSFORM SBP_WEBP_SOURCES PREPEND "${SBP_WEBP_DIR}/")

add_library(sbp_webp STATIC ${SBP_WEBP_SOURCES})
target_compile_definitions(sbp_webp PRIVATE HAVE_CONFIG_H)
target_include_directories(sbp_webp
    PUBLIC "${SBP_WEBP_DIR}/src"
    PRIVATE "${SBP_WEBP_DIR}")
# Vendored C is not held to /W4: it is upstream code, not ours.
if(MSVC)
    set_source_files_properties(${SBP_WEBP_SOURCES} PROPERTIES COMPILE_OPTIONS "/w")
    target_compile_definitions(sbp_webp PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    set_source_files_properties(${SBP_WEBP_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
endif()

# ---------------------------------------------------------------- core library
find_package(Threads REQUIRED)

add_library(sbp_core STATIC
    src/core/api.cpp
    src/core/paths.cpp
    src/core/log.cpp
    src/core/version.cpp
    src/pbr/detector.cpp
    src/pbr/material.cpp
    src/pbr/name_match.cpp
    src/pbr/serializer.cpp
    src/render/backend_registry.cpp
    src/render/cpu_backend.cpp
    src/render/image_io.cpp
    src/render/output_name.cpp
    src/render/settings_io.cpp
    src/render/preset.cpp
    src/render/exr_tiny.cpp
    src/render/tiff_io.cpp
    ${PROJECT_SOURCE_DIR}/third_party/miniz/miniz.c
    src/render/environment.cpp
    src/render/material_textures.cpp
    src/batch/batch.cpp
    ${SBP_EXR_SOURCES}
    ${SBP_METAL_SOURCES}
    ${SBP_D3D12_SOURCES}
)

target_include_directories(sbp_core
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
           $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>
           $<INSTALL_INTERFACE:include>
    PRIVATE ${PROJECT_SOURCE_DIR}/third_party)

# Vendored single-header libraries: SYSTEM so their warnings never gate our build.
target_include_directories(sbp_core SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/stb
    ${PROJECT_SOURCE_DIR}/third_party/tinyexr
    ${PROJECT_SOURCE_DIR}/third_party/miniz)

target_compile_definitions(sbp_core
    PUBLIC SBP_GIT_SHA="${SBP_GIT_SHA}"
    PUBLIC SBP_HAVE_TINYEXR=1
    PRIVATE MINIZ_NO_ARCHIVE_APIS MINIZ_NO_ARCHIVE_WRITING_APIS)

# Vendored C sources are not held to our warning policy (miniz in particular).
if(MSVC)
    set_source_files_properties(${PROJECT_SOURCE_DIR}/third_party/miniz/miniz.c
        PROPERTIES COMPILE_OPTIONS "/w")
else()
    set_source_files_properties(${PROJECT_SOURCE_DIR}/third_party/miniz/miniz.c
        PROPERTIES COMPILE_OPTIONS "-w")
endif()

target_link_libraries(sbp_core PUBLIC Threads::Threads PRIVATE sbp_webp)

if(SBP_HAVE_OPENEXR)
    target_link_libraries(sbp_core PRIVATE OpenEXR::OpenEXR)
    target_compile_definitions(sbp_core PUBLIC SBP_HAVE_OPENEXR=1)
endif()

if(SBP_HAVE_METAL)
    target_compile_definitions(sbp_core PUBLIC SBP_HAVE_METAL=1)
    target_include_directories(sbp_core PRIVATE
        "${PROJECT_SOURCE_DIR}/shaders/metal"
        "${SBP_METAL_GEN_DIR}")
    target_link_libraries(sbp_core PRIVATE "-framework Metal" "-framework Foundation")
    set_source_files_properties(src/render/metal_backend.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()

if(SBP_HAVE_D3D12)
    target_compile_definitions(sbp_core PUBLIC SBP_HAVE_D3D12=1)
    target_include_directories(sbp_core PRIVATE
        "${PROJECT_SOURCE_DIR}/shaders/metal"
        "${SBP_D3D12_GEN_DIR}")
    # d3d12/dxgi are OS components (no redistribution); d3dcompiler_47 ships with
    # every supported Windows build, which is what makes runtime HLSL viable.
    target_link_libraries(sbp_core PRIVATE d3d12 dxgi d3dcompiler)
    # NOMINMAX keeps the windows.h min/max macros away from std::min/std::max.
    target_compile_definitions(sbp_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# ---------------------------------------------------------------- warnings
# One interface target so every first-party binary shares the same flags. The
# tests carry UTF-8 sources and would otherwise be parsed with the machine's
# code page on Windows (/utf-8 is required, not cosmetic).
add_library(sbp_flags INTERFACE)
if(MSVC)
    target_compile_options(sbp_flags INTERFACE /W4 /permissive- /Zc:__cplusplus /utf-8)
    # std::getenv trips C4996 under /W4 + /WX; the tool only ever reads env vars.
    target_compile_definitions(sbp_flags INTERFACE _CRT_SECURE_NO_WARNINGS)
    if(SBP_WERROR)
        target_compile_options(sbp_flags INTERFACE /WX)
    endif()
else()
    target_compile_options(sbp_flags INTERFACE -Wall -Wextra -Wpedantic
                                                -Wshadow -Wconversion -Wsign-conversion)
    if(SBP_WERROR)
        target_compile_options(sbp_flags INTERFACE -Werror)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(sbp_flags INTERFACE -fno-omit-frame-pointer)
    endif()
endif()

target_link_libraries(sbp_core PRIVATE sbp_flags)

# tinyexr is a vendored header whose template instantiations land in this
# translation unit, where /external:W0 cannot mute them.
if(MSVC)
    set_source_files_properties(src/render/exr_tiny.cpp PROPERTIES COMPILE_OPTIONS "/w")
endif()

# ---------------------------------------------------------------- GUI
# An interactive lighting editor, kept out of the CLI artifact (ADR 0003 §4).
# Dear ImGui + the native Metal backend: one extra binary, still no runtime.
if(APPLE AND SBP_BUILD_GUI)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 23)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

    add_library(sbp_imgui STATIC
        third_party/imgui/imgui.cpp
        third_party/imgui/imgui_draw.cpp
        third_party/imgui/imgui_tables.cpp
        third_party/imgui/imgui_widgets.cpp
        third_party/imgui/backends/imgui_impl_metal.mm
        third_party/imgui/backends/imgui_impl_osx.mm
    )
    target_include_directories(sbp_imgui PUBLIC
        ${PROJECT_SOURCE_DIR}/third_party/imgui
        ${PROJECT_SOURCE_DIR}/third_party/imgui/backends)
    target_link_libraries(sbp_imgui PUBLIC
        "-framework Cocoa" "-framework Metal" "-framework MetalKit"
        "-framework QuartzCore" "-framework GameController" "-framework Foundation")
    # Vendored code: not held to this project's warning policy.
    set_source_files_properties(
        third_party/imgui/backends/imgui_impl_metal.mm
        third_party/imgui/backends/imgui_impl_osx.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")

    add_executable(sbp-gui src/gui/main.mm)
    target_link_libraries(sbp-gui PRIVATE sbp_core sbp_imgui sbp_flags)
    target_include_directories(sbp-gui PRIVATE ${PROJECT_SOURCE_DIR}/third_party)
    set_source_files_properties(src/gui/main.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(sbp-gui PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    message(STATUS "GUI editor: enabled (Dear ImGui + Metal)")
elseif(WIN32 AND SBP_BUILD_GUI)
    add_library(sbp_imgui STATIC
        third_party/imgui/imgui.cpp
        third_party/imgui/imgui_draw.cpp
        third_party/imgui/imgui_tables.cpp
        third_party/imgui/imgui_widgets.cpp
        third_party/imgui/backends/imgui_impl_win32.cpp
        third_party/imgui/backends/imgui_impl_dx12.cpp
    )
    target_include_directories(sbp_imgui PUBLIC
        ${PROJECT_SOURCE_DIR}/third_party/imgui
        ${PROJECT_SOURCE_DIR}/third_party/imgui/backends)

    add_executable(sbp-gui WIN32 src/gui/main_win32.cpp)
    target_link_libraries(sbp-gui PRIVATE sbp_core sbp_imgui sbp_flags
        d3d12 dxgi d3dcompiler ole32 comdlg32 shell32 dbghelp shlwapi user32 gdi32)
    target_include_directories(sbp-gui PRIVATE ${PROJECT_SOURCE_DIR}/third_party)
    target_compile_definitions(sbp-gui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    set_target_properties(sbp-gui PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    if(MSVC)
        target_compile_options(sbp-gui PRIVATE /utf-8 /wd4100 /wd4189 /wd4706 /wd26495 /wd26812 /MP)
    endif()
    message(STATUS "GUI editor: enabled (Dear ImGui + Win32/DX12)")
endif()

# ---------------------------------------------------------------- CLI
if(SBP_BUILD_CLI)
    add_executable(sbp src/cli/main.cpp)
    target_include_directories(sbp PRIVATE ${PROJECT_SOURCE_DIR}/third_party)
    target_link_libraries(sbp PRIVATE sbp_core sbp_flags)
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

if(SBP_PACKAGE_PORTABLE)
    include(PackagePortable)
endif()
