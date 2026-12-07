// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "sbp/core/result.hpp"
#include "sbp/pbr/material.hpp"

namespace sbp {

/// 8-bit RGBA or 16-bit float RGBA image, top-left origin.
struct ImageBuffer {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    enum class Format { Rgba8, Rgba16F } format = Format::Rgba8;
    std::vector<std::uint8_t> pixels;   // tightly packed, no row padding
    [[nodiscard]] bool empty() const noexcept { return pixels.empty(); }
};

enum class Tonemap : std::uint8_t { Aces = 0, Agx, Reinhard, Linear };

struct CameraSettings {
    float yaw_deg = 0.0f;
    float pitch_deg = 8.0f;
    float distance_scale = 1.0f;      // 1.0 = framing preset for the shader ball
    float fov_y_deg = 32.0f;
};

struct LightingSettings {
    std::string envmap_path;          // empty = bundled neutral studio HDRI
    float env_intensity = 1.0f;
    float key_light_intensity = 3.0f; // analytic key light on top of IBL
    float rotation_deg = 0.0f;        // envmap rotation
    bool ground_plane = true;
};

struct RenderSettings {
    std::uint32_t width = 512;
    std::uint32_t height = 512;
    std::uint32_t spp = 64;           // progressive accumulation target
    std::uint32_t max_gpu_samples = 0;  // 0 = let backend choose
    Tonemap tonemap = Tonemap::Aces;
    float exposure = 0.0f;            // in stops
    CameraSettings camera;
    LightingSettings lighting;
    bool wireframe_overlay = false;   // debug aid: UV / normal visualization
};

struct RenderStats {
    std::string backend;              // "vulkan" | "metal" | "cpu"
    std::string device_name;
    double cpu_ms = 0.0;              // upload + submit + readback
    double gpu_ms = 0.0;              // timestamp query, 0 when unavailable
    std::uint64_t vram_bytes = 0;     // resident texture + target memory
    std::uint32_t samples_rendered = 0;
    bool fell_back = false;           // true when GPU init failed and CPU ran
    std::string fallback_reason;
};

struct PreviewRequest {
    MaterialSet material;
    RenderSettings settings;
    std::string output_path;          // .png | .jpg | .exr inferred from extension
};

struct PreviewResult {
    ImageBuffer image;
    RenderStats stats;
};

/// Rendering backend abstraction. GPU backends are preferred; the CPU backend
/// exists for CI machines and headless servers without a usable device.
///
/// Threading contract: a backend instance is NOT thread-safe. The batch engine
/// creates one instance per worker thread (or a shared queue injected later).
class IRenderBackend {
public:
    virtual ~IRenderBackend() = default;

    [[nodiscard]] virtual const char* name() const noexcept = 0;
    [[nodiscard]] virtual bool is_gpu() const noexcept = 0;
    [[nodiscard]] virtual Result<std::string> device_info() const = 0;

    /// Allocate targets and upload the material's textures. Called once per set.
    [[nodiscard]] virtual Result<bool> prepare(const MaterialSet& material,
                                               const RenderSettings& settings) = 0;

    /// Render one image. Must be deterministic for identical inputs.
    [[nodiscard]] virtual Result<PreviewResult> render(const RenderSettings& settings) = 0;

    /// Release per-material GPU resources.
    virtual void release_material() = 0;
};

/// Backend selection: tries GPU backends in preference order, then CPU.
struct BackendSelection {
    std::vector<std::string> preference = {"vulkan", "metal", "cpu"};
    bool allow_cpu_fallback = true;
    std::uint32_t gpu_index = 0;
};

[[nodiscard]] Result<std::unique_ptr<IRenderBackend>> create_backend(
    const BackendSelection& selection = {});

/// Enumerate backends that can actually be initialised on this machine.
[[nodiscard]] std::vector<std::string> available_backends();

/// Write an ImageBuffer to disk (.png/.jpg/.exr by extension).
[[nodiscard]] Result<bool> write_image(const ImageBuffer& image, const std::string& path);

}  // namespace sbp
