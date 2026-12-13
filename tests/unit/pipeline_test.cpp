// SPDX-License-Identifier: MIT
//
// End-to-end pipeline test: detection -> sidecar roundtrip ->
// CPU render determinism. Uses the checked-in example set, so it also guards
// the real-world Poly Haven naming path.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "material_textures.hpp"
#include "sbp/api.hpp"
#include "sbp/render/image_io.hpp"
#include "test_scratch.hpp"

namespace fs = std::filesystem;
using sbp::test::scratch_dir;

namespace {

// The GPU backend this host can actually build: Metal on macOS, Direct3D 12 on
// Windows. Both are held to the same parity thresholds below.
#if defined(SBP_HAVE_METAL)
constexpr const char* kGpuBackend = "metal";
constexpr const char* kGpuLabel = "Metal";
#elif defined(SBP_HAVE_D3D12)
constexpr const char* kGpuBackend = "d3d12";
constexpr const char* kGpuLabel = "D3D12";
#else
constexpr const char* kGpuBackend = "";
constexpr const char* kGpuLabel = "GPU";
#endif

int g_failures = 0;

bool resolved_has_bump_fallback(const std::vector<std::string>& warnings) {
    for (const auto& warning : warnings) {
        if (warning.find("normal-map-missing") != std::string::npos) return true;
    }
    return false;
}

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    } else {
        std::printf("ok   : %s\n", what.c_str());
    }
}

std::uint64_t fnv1a(const std::vector<std::uint8_t>& bytes) {
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (std::uint8_t b : bytes) {
        hash ^= b;
        hash *= 0x100000001b3ull;
    }
    return hash;
}

bool read_file(const fs::path& path, std::vector<std::uint8_t>& out) {
    std::FILE* fh = std::fopen(path.string().c_str(), "rb");
    if (fh == nullptr) return false;
    out.clear();
    std::uint8_t buffer[4096];
    std::size_t read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), fh)) > 0) {
        out.insert(out.end(), buffer, buffer + read);
    }
    std::fclose(fh);
    return true;
}

/// PSNR between an 8-bit RGBA render and a decoded reference image (alpha excluded).
double psnr_rgba8(const std::vector<std::uint8_t>& pixels, const sbp::Texture2D& reference) {
    if (reference.data.size() != pixels.size() || pixels.empty()) return 0.0;
    double sum_sq = 0.0;
    std::size_t samples = 0;
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        if (i % 4u == 3u) continue;
        const double expected = static_cast<double>(reference.data[i]) * 255.0;
        const double d = static_cast<double>(pixels[i]) - expected;
        sum_sq += d * d;
        ++samples;
    }
    const double mse = samples > 0 ? sum_sq / static_cast<double>(samples) : 1.0;
    return mse <= 1e-9 ? 99.0 : 10.0 * std::log10(65025.0 / mse);
}

}  // namespace

int main() {
    // ---- detection on the example set (no cache writes: keeps the tree clean)
    sbp::DetectOptions options;
    options.cache = sbp::CachePolicy::Disabled;
    const fs::path example = fs::path(SBP_REPO_DIR) / "examples" / "plank_flooring_04";

    auto report = sbp::detect_folder(example.string(), options);
    check(report.ok(), "detect_folder succeeds on examples/plank_flooring_04");
    if (!report.ok()) return 1;
    check(report.value().sets.size() == 1, "exactly one material set is detected");
    if (report.value().sets.empty()) return 1;

    const sbp::MaterialSet& set = report.value().sets.front();
    check(set.name == "plank_flooring_04", "set name strips map + resolution tokens");
    // The keyword table is vendor-neutral, so no vendor is inferred from the
    // filename layout any more; "generic" means no fallback rule was needed.
    check(set.profile_id == "generic", "keyword matching needs no vendor profile");
    check(set.confidence >= 0.85f, "set confidence is above the auto-accept threshold");
    check(set.find(sbp::TextureRole::BaseColor) != nullptr, "BaseColor bound");
    check(set.find(sbp::TextureRole::Normal) != nullptr, "Normal bound");
    check(set.find(sbp::TextureRole::Roughness) != nullptr, "Roughness bound (packed or dedicated)");
    check(set.find(sbp::TextureRole::Height) != nullptr, "Height bound");
    check(set.maps.size() >= 6, "at least six bindings including expanded packed channels");

    // Packed ARM must expand into AO / Roughness / Metallic on distinct channels.
    int packed_bindings = 0;
    for (const auto& binding : set.maps) {
        if (binding.channel_mask != 0xF) ++packed_bindings;
    }
    check(packed_bindings >= 3, "ARM map expands into three channel bindings");

    // Detection lists both candidates. Check the slots the shader actually gets.
    {
        sbp::MaterialTextures textures;
        std::string error;
        check(sbp::resolve_material_textures(set, textures, error), "example textures resolve");
        check(textures.base.valid() && textures.height.valid() && textures.metallic.valid() &&
                  textures.ao.valid() && textures.roughness.valid(),
              "base, height, metallic, AO and roughness are available");
#if defined(SBP_HAVE_OPENEXR)
        check(textures.failed == 0 && textures.normal.valid(), "OpenEXR decodes the DWAA normal");
        check(textures.roughness.channel == -1 && textures.roughness.tex != textures.metallic.tex,
              "dedicated DWAA roughness takes priority over ARM");
#else
        check(textures.failed == 2 && !textures.normal.valid(),
              "only the two DWAA maps fail without OpenEXR");
        check(textures.roughness.channel == 1 && textures.roughness.tex == textures.metallic.tex,
              "roughness falls back to the green channel of the ARM texture");
#endif
    }

    // ---- sidecar roundtrip
    const fs::path tmp = scratch_dir("sbp_pipeline_test");
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    sbp::MaterialSet copy = set;
    copy.name = "roundtrip";
    // Keep source_dir: the sidecar records paths relative to it, exactly as a
    // sidecar that is later moved or regenerated would.
    const fs::path sidecar = tmp / "roundtrip.pbr.json";

    auto written = sbp::write_sidecar_to(copy, sidecar);
    check(written.ok(), "sidecar write succeeds");
    check(fs::exists(sidecar), "sidecar file exists");

    auto read_back = sbp::read_sidecar(sidecar);
    check(read_back.ok(), "sidecar read succeeds");
    if (read_back.ok()) {
        check(read_back.value().name == "roundtrip", "sidecar keeps the set name");
        check(read_back.value().maps.size() == set.maps.size(), "sidecar keeps every binding");
        check(!read_back.value().fingerprints.empty(), "sidecar stores fingerprints");
        auto fresh = sbp::sidecar_is_fresh(read_back.value());
        check(fresh.ok() && fresh.value(), "sidecar fingerprints match the textures");
    }

    // ---- render determinism on the CPU backend
    sbp::BackendSelection selection;
    selection.preference = {"cpu"};
    auto backend = sbp::create_backend(selection);
    check(backend.ok(), "CPU backend instantiates");
    if (backend.ok()) {
        sbp::RenderSettings settings;
        settings.width = 64;
        settings.height = 64;
        settings.spp = 4;

        auto prepared = backend.value()->prepare(set, settings);
        check(prepared.ok(), "material prepares on the CPU backend");

        auto first = backend.value()->render(settings);
        auto second = backend.value()->render(settings);
        check(first.ok() && second.ok(), "two renders succeed");
        if (first.ok() && second.ok()) {
            check(first.value().image.width == 64 && first.value().image.height == 64,
                  "render target honours the requested size");
            check(first.value().image.pixels == second.value().image.pixels,
                  "renders are bit-exact for identical inputs");
#if defined(SBP_HAVE_OPENEXR)
            // With OpenEXR linked, the EXR normal/roughness maps must decode:
            // no "texture-unreadable" warnings for this set.
            bool unreadable = false;
            for (const auto& warning : first.value().stats.warnings) {
                if (warning.find("texture-unreadable") != std::string::npos) unreadable = true;
            }
            check(!unreadable, "EXR maps decode when built with OpenEXR");
            check(!resolved_has_bump_fallback(first.value().stats.warnings),
                  "no displacement-bump fallback is needed for normals");
#else
            check(resolved_has_bump_fallback(first.value().stats.warnings),
                  "the DWAA sample falls back to displacement without OpenEXR");
#endif

            bool has_non_background = false;
            for (std::size_t i = 0; i < first.value().image.pixels.size(); i += 4) {
                if (first.value().image.pixels[i] > 40) {
                    has_non_background = true;
                    break;
                }
            }
            check(has_non_background, "image contains shaded geometry");
        }
    }

    // ---- backdrop exactness: a solid colour must come out as requested
    {
        sbp::BackendSelection cpu_selection;
        cpu_selection.preference = {"cpu"};
        auto cpu_backend = sbp::create_backend(cpu_selection);
        check(cpu_backend.ok(), "CPU backend available for backdrop check");
        if (cpu_backend.ok()) {
            sbp::RenderSettings settings;
            settings.width = 48;
            settings.height = 48;
            settings.spp = 1;
            settings.background = sbp::BgMode::Solid;
            settings.bg_color[0] = 0.09f;
            settings.bg_color[1] = 0.098f;
            settings.bg_color[2] = 0.112f;
            auto prepared = cpu_backend.value()->prepare(set, settings);
            auto rendered = cpu_backend.value()->render(settings);
            check(prepared.ok() && rendered.ok(), "backdrop render succeeds");
            if (rendered.ok()) {
                const auto& px = rendered.value().image.pixels;
                const std::size_t corner = 0;   // top-left is always backdrop
                char buffer[128];
                std::snprintf(buffer, sizeof(buffer),
                              "solid backdrop is exact (got %u,%u,%u alpha %u)",
                              static_cast<unsigned>(px[corner + 0]),
                              static_cast<unsigned>(px[corner + 1]),
                              static_cast<unsigned>(px[corner + 2]),
                              static_cast<unsigned>(px[corner + 3]));
                const bool exact = px[corner + 0] == 23 && px[corner + 1] == 25 &&
                                   px[corner + 2] == 29 && px[corner + 3] == 255;
                check(exact, buffer);

                // Transparent output must carry alpha 0 in the backdrop.
                sbp::RenderSettings alpha_settings = settings;
                alpha_settings.background = sbp::BgMode::Transparent;
                auto alpha_image = cpu_backend.value()->render(alpha_settings);
                if (alpha_image.ok()) {
                    check(alpha_image.value().image.pixels[3] == 0,
                          "transparent backdrop has zero alpha");
                }
            }
        }
    }

#if defined(SBP_HAVE_METAL) || defined(SBP_HAVE_D3D12)
    // ---- GPU parity: the platform GPU kernel must match the CPU reference
    {
        sbp::RenderSettings settings;
        settings.width = 96;
        settings.height = 96;
        settings.spp = 16;

        sbp::BackendSelection cpu_selection;
        cpu_selection.preference = {"cpu"};
        sbp::BackendSelection gpu_selection;
        gpu_selection.preference = {kGpuBackend};
        gpu_selection.allow_cpu_fallback = false;

        // PSNR helper over RGB (alpha excluded).
        auto rgb_psnr = [](const auto& a, const auto& b) {
            if (a.size() != b.size() || a.empty()) return 0.0;
            double sum_sq = 0.0;
            std::size_t samples = 0;
            for (std::size_t i = 0; i < a.size(); ++i) {
                if (i % 4 == 3) continue;
                const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
                sum_sq += d * d;
                ++samples;
            }
            const double mse = samples > 0 ? sum_sq / static_cast<double>(samples) : 1.0;
            return mse <= 1e-9 ? 99.0 : 10.0 * std::log10((255.0 * 255.0) / mse);
        };

        auto cpu_backend = sbp::create_backend(cpu_selection);
        auto gpu_backend = sbp::create_backend(gpu_selection);
        if (gpu_backend.ok() && cpu_backend.ok()) {
            check(cpu_backend.value()->prepare(set, settings).ok(), "reference prepares on CPU");
            check(gpu_backend.value()->prepare(set, settings).ok(),
                  std::string("material prepares on ") + kGpuLabel);
            auto cpu_image = cpu_backend.value()->render(settings);
            auto gpu_image = gpu_backend.value()->render(settings);
            check(cpu_image.ok() && gpu_image.ok(),
                  std::string("CPU and ") + kGpuLabel + " both render");
            if (cpu_image.ok() && gpu_image.ok()) {
                const double psnr = rgb_psnr(cpu_image.value().image.pixels,
                                             gpu_image.value().image.pixels);
                char buffer[96];
                std::snprintf(buffer, sizeof(buffer),
                              "%s matches CPU reference (PSNR %.1f dB >= 40)", kGpuLabel, psnr);
                check(psnr >= 40.0, buffer);
            }

            // Background composition parity: solid mode bakes the colour into
            // every backdrop pixel and forces alpha to opaque, while the
            // transparent default keeps the coverage alpha. Both paths run in
            // display space after tonemapping, so they must agree per pixel.
            sbp::RenderSettings solid_settings = settings;
            solid_settings.background = sbp::BgMode::Solid;
            solid_settings.bg_color[0] = 0.09f;
            solid_settings.bg_color[1] = 0.098f;
            solid_settings.bg_color[2] = 0.112f;
            auto solid_cpu = cpu_backend.value()->render(solid_settings);
            auto solid_gpu = gpu_backend.value()->render(solid_settings);
            check(solid_cpu.ok() && solid_gpu.ok(),
                  std::string("CPU and ") + kGpuLabel + " both render a solid background");
            if (solid_cpu.ok() && solid_gpu.ok()) {
                const double psnr = rgb_psnr(solid_cpu.value().image.pixels,
                                             solid_gpu.value().image.pixels);
                char buffer[112];
                std::snprintf(buffer, sizeof(buffer),
                              "%s solid background matches CPU (PSNR %.1f dB >= 40)", kGpuLabel,
                              psnr);
                check(psnr >= 40.0, buffer);
                const auto& px = solid_gpu.value().image.pixels;
                check(px[3] == 255, std::string(kGpuLabel) + " solid backdrop is opaque");
            }

            // Transparent backdrop must carry alpha 0 at the corner (the sphere
            // projects nowhere near it) on both backends.
            if (gpu_image.ok() && cpu_image.ok()) {
                check(gpu_image.value().image.pixels[3] == 0 &&
                          cpu_image.value().image.pixels[3] == 0,
                      std::string("both backends keep a zero-alpha corner in ") +
                          "transparent mode");
            }

            auto again = gpu_backend.value()->render(settings);
            check(again.ok() && gpu_image.ok() &&
                      again.value().image.pixels == gpu_image.value().image.pixels,
                  std::string(kGpuLabel) + " renders are bit-exact across runs");

            // ---- equirect environment parity (when the sample map is present)
            const std::string env_path =
                std::string(SBP_REPO_DIR) + "/assets/envmaps/studio_equirect.png";
            if (fs::exists(env_path)) {
                sbp::RenderSettings env_settings = settings;
                env_settings.lighting.envmap_path = env_path;
                env_settings.lighting.env_intensity = 1.0f;
                env_settings.lighting.env_rotation_deg = 25.0f;
                check(cpu_backend.value()->prepare(set, env_settings).ok(),
                      "CPU prepares with an equirect environment");
                check(gpu_backend.value()->prepare(set, env_settings).ok(),
                      std::string(kGpuLabel) + " prepares with an equirect environment");
                auto env_cpu = cpu_backend.value()->render(env_settings);
                auto env_gpu = gpu_backend.value()->render(env_settings);
                check(env_cpu.ok() && env_gpu.ok(), "both backends render with the environment");
                if (env_cpu.ok() && env_gpu.ok()) {
                    if (cpu_image.ok()) {
                        check(env_cpu.value().image.pixels != cpu_image.value().image.pixels,
                              "the environment map changes the reference image");
                    }
                    const double psnr = rgb_psnr(env_cpu.value().image.pixels,
                                                 env_gpu.value().image.pixels);
                    char buffer[128];
                    std::snprintf(buffer, sizeof(buffer),
                                  "environment mode matches across backends (PSNR %.1f dB >= 35)",
                                  psnr);
                    check(psnr >= 35.0, buffer);
                }
            } else {
                std::printf("skip : environment sample map not present\n");
            }
        } else {
            std::printf("skip : %s backend unavailable on this host\n", kGpuLabel);
        }
    }
#endif

    // ---- determinism: identical inputs must produce byte-identical PNGs (A10)
    {
        sbp::RenderSettings settings;
        settings.width = 96;
        settings.height = 96;
        settings.spp = 4;

        for (const std::string name : {"cpu", kGpuBackend}) {
            if (name != "cpu" && sbp::available_backends().size() < 2) {
                std::printf("skip : %s determinism (backend unavailable)\n", kGpuLabel);
                continue;
            }
            sbp::BackendSelection det_selection;
            det_selection.preference = {name};
            det_selection.allow_cpu_fallback = name == "cpu";
            std::vector<std::uint64_t> hashes;
            bool ok = true;
            const fs::path det_tmp = scratch_dir("sbp_determinism");
            std::error_code det_ec;
            fs::create_directories(det_tmp, det_ec);
            for (int run = 0; run < 10; ++run) {
                sbp::PreviewRequest request;
                request.material = set;
                request.settings = settings;
                request.output_path =
                    (det_tmp / (name + "_" + std::to_string(run) + ".png")).string();
                auto result = sbp::render_preview(request, det_selection);
                std::vector<std::uint8_t> bytes;
                if (!result.ok() || !read_file(request.output_path, bytes)) {
                    ok = false;
                    break;
                }
                hashes.push_back(fnv1a(bytes));
                fs::remove(request.output_path, det_ec);
            }
            bool identical = ok && !hashes.empty();
            for (std::uint64_t hash : hashes) {
                if (hash != hashes.front()) identical = false;
            }
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer), "%s: 10 identical inputs give byte-identical PNGs",
                          name.c_str());
            check(identical, buffer);
        }
    }

    // ---- golden image regression on the CPU reference renderer
    {
        const fs::path golden_path =
            fs::path(SBP_REPO_DIR) / "tests" / "data" / "golden" / "cpu_plank_128_8.png";
        sbp::Texture2D golden;
        std::string golden_error;
        if (!golden.load(golden_path.string(), sbp::ColorSpace::Raw, golden_error)) {
            check(false, "cannot load CPU reference image: " + golden_error);
        } else {
            sbp::RenderSettings settings;
            settings.width = 128;
            settings.height = 128;
            settings.spp = 8;
            settings.background = sbp::BgMode::Solid;

            sbp::PreviewRequest request;
            request.material = set;
            request.settings = settings;
            request.output_path = (tmp / "test_golden_render.png").string();
            auto result = sbp::render_preview(request, selection);
            auto again = sbp::render_preview(request, selection);
            check(result.ok() && again.ok(), "both golden renders succeed");
            if (result.ok() && again.ok()) {
                check(result.value().image.pixels == again.value().image.pixels,
                      "golden render is stable in-process");
                check(golden.width == 128 && golden.height == 128 &&
                          result.value().image.width == 128 && result.value().image.height == 128,
                      "CPU render and reference are both 128x128");
                const double psnr = psnr_rgba8(result.value().image.pixels, golden);
                char buffer[160];
                std::snprintf(buffer, sizeof(buffer),
                              "CPU render matches golden cpu_plank_128_8.png (PSNR %.2f dB >= 40)",
                              psnr);
                check(psnr >= 40.0, buffer);
            }
        }
    }

    int exit_code = 0;
    if (g_failures == 0) {
        std::printf("\nall pipeline checks passed\n");
    } else {
        std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
        exit_code = 1;
    }

    // The scratch root can be the repo's working directory when no writable
    // temp dir exists; do not leave stub textures behind in either case.
    fs::remove_all(tmp, ec);

    return exit_code;
}
