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
enum class BgMode : std::uint8_t { Transparent = 0, Gradient, Solid };

struct CameraSettings {
    float yaw_deg = 0.0f;
    float pitch_deg = 8.0f;
    float distance_scale = 0.85f;     // 1.0 = framing preset for the shader ball
    float fov_y_deg = 32.0f;
};

/// Studio lighting parameters. Defaults mirror the polyhaven-preview preset
/// (the bundled PolyHaven-style look): broad soft top key, warm fill, lifted
/// ambient so the limb stays readable, analytic rig (no envmap) by default.
struct LightingSettings {
    std::string envmap_path;          // equirect HDR/EXR/PNG; empty = analytic studio rig
    float env_intensity = 0.0f;       // image-based light multiplier; also scales the
                                      // analytic rig's lobes (0 = key/fill/ambient only,
                                      // the polyhaven-preview look). Paths that pick a
                                      // map explicitly (GUI default HDRI, --envmap)
                                      // raise this to 1.0 automatically.
    float env_rotation_deg = 0.0f;    // rotate the environment (and its lobes) around Y

    float key_intensity = 1.8f;       // key light multiplier, 0 disables it
    float key_azimuth_deg = -15.0f;   // 0 = +X, 90 = +Z (degrees, CCW seen from above)
    float key_elevation_deg = 45.0f;  // -90 .. 90
    float key_size_deg = 30.0f;       // angular radius of the key source (highlight width)
    float key_color[3] = {1.0f, 1.0f, 1.0f};     // linear radiance tint

    float fill_intensity = 1.4f;      // cool fill from the opposite side
    float fill_color[3] = {0.68f, 0.77f, 0.84f};

    float rim_intensity = 0.4f;       // rim/back softbox multiplier (analytic rig only)
    float ambient = 0.35f;            // flat ambient added to the diffuse term (linear)

    bool ground_plane = false;        // opt-in studio floor (y = -1, contact shadow)
};

struct RenderSettings {
    std::uint32_t width = 512;
    std::uint32_t height = 512;
    std::uint32_t spp = 16;           // target samples per pixel; rounded to the nearest
                                      // square grid (1/4/9/16/25/36/49/64) by the backends
    Tonemap tonemap = Tonemap::Agx;
    float exposure = 1.4f;            // in stops (AgX shoulder compression eats exposure)
    float tiling = 3.0f;              // UV repeat count over the sphere
    float normal_strength = 1.0f;     // normal map intensity (0 disables)
    float height_strength = 0.15f;    // displacement-as-bump intensity
    // Cut-out by default: the preview is a product shot, so it ships with an
    // alpha channel instead of a baked backdrop. BgMode::Solid / ::Gradient
    // bake a backdrop and drop the alpha; the ground plane is off by default
    // because it would fill the transparent area with an opaque sheet.
    BgMode background = BgMode::Transparent;
    float bg_color[3] = {0.0932f, 0.0932f, 0.0932f};   // ~#181818 neutral dark grey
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
    std::vector<std::string> warnings;  // unreadable maps, substituted channels, ...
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
    std::vector<std::string> preference = {"vulkan", "metal", "d3d12", "cpu"};
    bool allow_cpu_fallback = true;
    std::uint32_t gpu_index = 0;
};

/// Create a backend by preference order. When a GPU backend is compiled in but
/// cannot be initialised (driver, shader compilation, device lost), the next
/// preference is tried and CPU fallback is used when allowed. `fallback_reason`
/// receives the reason for that degradation so callers can surface it.
[[nodiscard]] Result<std::unique_ptr<IRenderBackend>> create_backend(
    const BackendSelection& selection = {}, std::string* fallback_reason = nullptr);

/// Enumerate backends that can actually be initialised on this machine.
[[nodiscard]] std::vector<std::string> available_backends();

/// Write an ImageBuffer to disk (.png/.jpg/.exr by extension).
[[nodiscard]] Result<bool> write_image(const ImageBuffer& image, const std::string& path);

}  // namespace sbp
