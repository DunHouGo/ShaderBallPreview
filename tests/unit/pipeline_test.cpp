// SPDX-License-Identifier: MIT
//
// End-to-end pipeline test: profiles -> detection -> sidecar roundtrip ->
// CPU render determinism. Uses the checked-in example set, so it also guards
// the real-world Poly Haven naming path.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "sbp/api.hpp"

namespace fs = std::filesystem;

namespace {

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

}  // namespace

int main() {
    // ---- profiles
    auto profiles = sbp::builtin_profiles();
    check(profiles.ok(), "builtin profiles load");
    if (!profiles.ok()) return 1;
    check(profiles.value().size() >= 5, "at least five profiles are available");

    // ---- detection on the example set (no cache writes: keeps the tree clean)
    sbp::DetectOptions options;
    options.cache = sbp::CachePolicy::Disabled;
    const fs::path example = fs::path(SBP_REPO_DIR) / "examples" / "plank_flooring_04";

    auto report = sbp::detect_folder(example.string(), options);
    check(report.ok(), "detect_folder succeeds on examples/plank_flooring_04");
    if (!report.ok()) return 1;
    check(report.value().sets.size() == 1, "exactly one material set is detected");

    const sbp::MaterialSet& set = report.value().sets.front();
    check(set.name == "plank_flooring_04", "set name strips map + resolution tokens");
    check(set.profile_id == "polyhaven", "profile attributed to polyhaven");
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

    // ---- sidecar roundtrip
    const fs::path tmp = fs::temp_directory_path() / "sbp_pipeline_test";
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
        settings.lighting.ground_plane = false;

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
            settings.lighting.ground_plane = false;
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

#if defined(SBP_HAVE_METAL)
    // ---- GPU parity: the Metal kernel must match the CPU reference closely
    {
        sbp::RenderSettings settings;
        settings.width = 96;
        settings.height = 96;
        settings.spp = 4;
        settings.lighting.ground_plane = true;

        sbp::BackendSelection cpu_selection;
        cpu_selection.preference = {"cpu"};
        sbp::BackendSelection gpu_selection;
        gpu_selection.preference = {"metal"};

        auto cpu_backend = sbp::create_backend(cpu_selection);
        auto gpu_backend = sbp::create_backend(gpu_selection);
        if (gpu_backend.ok() && cpu_backend.ok()) {
            check(cpu_backend.value()->prepare(set, settings).ok(), "reference prepares on CPU");
            check(gpu_backend.value()->prepare(set, settings).ok(), "material prepares on Metal");
            auto cpu_image = cpu_backend.value()->render(settings);
            auto gpu_image = gpu_backend.value()->render(settings);
            check(cpu_image.ok() && gpu_image.ok(), "CPU and Metal both render");
            if (cpu_image.ok() && gpu_image.ok()) {
                const auto& a = cpu_image.value().image.pixels;
                const auto& b = gpu_image.value().image.pixels;
                check(a.size() == b.size(), "both backends produce the same image size");
                double sum_sq = 0.0;
                std::size_t samples = 0;
                if (a.size() == b.size()) {
                    for (std::size_t i = 0; i < a.size(); ++i) {
                        if (i % 4 == 3) continue;
                        const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
                        sum_sq += d * d;
                        ++samples;
                    }
                }
                const double mse = samples > 0 ? sum_sq / static_cast<double>(samples) : 1.0;
                const double psnr =
                    mse <= 1e-9 ? 99.0 : 10.0 * std::log10((255.0 * 255.0) / mse);
                char buffer[96];
                std::snprintf(buffer, sizeof(buffer), "Metal matches CPU reference (PSNR %.1f dB >= 40)",
                              psnr);
                check(psnr >= 40.0, buffer);
            }
            auto again = gpu_backend.value()->render(settings);
            check(again.ok() && gpu_image.ok() &&
                      again.value().image.pixels == gpu_image.value().image.pixels,
                  "Metal renders are bit-exact across runs");

            // ---- equirect environment parity (when the sample map is present)
            const std::string env_path =
                std::string(SBP_REPO_DIR) + "/assets/envmaps/studio_equirect.png";
            if (fs::exists(env_path)) {
                sbp::RenderSettings env_settings = settings;
                env_settings.lighting.envmap_path = env_path;
                env_settings.lighting.env_rotation_deg = 25.0f;
                check(cpu_backend.value()->prepare(set, env_settings).ok(),
                      "CPU prepares with an equirect environment");
                check(gpu_backend.value()->prepare(set, env_settings).ok(),
                      "Metal prepares with an equirect environment");
                auto env_cpu = cpu_backend.value()->render(env_settings);
                auto env_gpu = gpu_backend.value()->render(env_settings);
                check(env_cpu.ok() && env_gpu.ok(), "both backends render with the environment");
                if (env_cpu.ok() && env_gpu.ok()) {
                    const auto& a = env_cpu.value().image.pixels;
                    const auto& b = env_gpu.value().image.pixels;
                    double sum_sq = 0.0;
                    std::size_t samples = 0;
                    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
                        if (i % 4 == 3) continue;
                        const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
                        sum_sq += d * d;
                        ++samples;
                    }
                    const double mse = samples > 0 ? sum_sq / static_cast<double>(samples) : 1.0;
                    const double psnr = mse <= 1e-9 ? 99.0 : 10.0 * std::log10(65025.0 / mse);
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
            std::printf("skip : Metal backend unavailable on this host\n");
        }
    }
#endif

    if (g_failures == 0) {
        std::printf("\nall pipeline checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}
