// SPDX-License-Identifier: MIT
//
// RenderSettings JSON contract: the GUI presets, and later the MCP/Python
// surfaces, all read and write this document, so it gets its own test.

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "sbp/render/settings_io.hpp"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    } else {
        std::printf("ok   : %s\n", what.c_str());
    }
}

bool nearly(float a, float b) { return std::fabs(a - b) < 1e-4f; }

}  // namespace

int main() {
    sbp::RenderSettings source;
    source.width = 900;
    source.height = 600;
    source.spp = 32;
    source.tonemap = sbp::Tonemap::Agx;
    source.exposure = 0.75f;
    source.tiling = 3.5f;
    source.normal_strength = 1.4f;
    source.height_strength = 0.6f;
    source.background = sbp::BgMode::Gradient;
    source.bg_color[0] = 0.11f;
    source.bg_color[1] = 0.12f;
    source.bg_color[2] = 0.13f;
    source.camera.yaw_deg = 33.0f;
    source.camera.pitch_deg = 12.0f;
    source.camera.distance_scale = 1.2f;
    source.camera.fov_y_deg = 28.0f;
    source.lighting.envmap_path = "/library/studio.exr";
    source.lighting.env_intensity = 1.7f;
    source.lighting.env_rotation_deg = 45.0f;
    source.lighting.key_intensity = 2.2f;
    source.lighting.key_azimuth_deg = -110.0f;
    source.lighting.key_elevation_deg = 41.0f;
    source.lighting.key_size_deg = 7.5f;
    source.lighting.key_color[0] = 1.0f;
    source.lighting.key_color[1] = 0.8f;
    source.lighting.key_color[2] = 0.6f;
    source.lighting.fill_intensity = 0.55f;
    source.lighting.fill_color[0] = 0.5f;
    source.lighting.fill_color[1] = 0.7f;
    source.lighting.fill_color[2] = 0.95f;
    source.lighting.rim_intensity = 1.9f;
    source.lighting.ambient = 0.08f;
    source.lighting.ground_plane = true;

    const std::string text = sbp::settings_to_json(source);
    auto parsed = sbp::settings_from_json(text);
    check(parsed.ok(), "settings roundtrip parses");
    if (parsed.ok()) {
        const sbp::RenderSettings& back = parsed.value();
        check(back.width == source.width && back.height == source.height,
              "dimensions survive the roundtrip");
        check(back.spp == source.spp, "spp survives the roundtrip");
        check(back.tonemap == source.tonemap, "tonemap survives as a name");
        check(back.background == source.background, "background mode survives as a name");
        check(nearly(back.exposure, source.exposure) && nearly(back.tiling, source.tiling) &&
                  nearly(back.normal_strength, source.normal_strength) &&
                  nearly(back.height_strength, source.height_strength),
              "scalar shading values survive");
        check(back.lighting.envmap_path == source.lighting.envmap_path,
              "environment path survives");
        check(nearly(back.lighting.key_azimuth_deg, source.lighting.key_azimuth_deg) &&
                  nearly(back.lighting.key_elevation_deg, source.lighting.key_elevation_deg) &&
                  nearly(back.lighting.key_intensity, source.lighting.key_intensity) &&
                  nearly(back.lighting.key_size_deg, source.lighting.key_size_deg),
              "key light values survive");
        check(nearly(back.lighting.key_color[1], source.lighting.key_color[1]) &&
                  nearly(back.lighting.fill_color[2], source.lighting.fill_color[2]),
              "light tints survive");
        check(back.lighting.ground_plane, "ground plane flag survives");
        check(nearly(back.camera.pitch_deg, source.camera.pitch_deg) &&
                  nearly(back.camera.distance_scale, source.camera.distance_scale),
              "camera values survive");
        check(back.wireframe_overlay == source.wireframe_overlay, "unused fields stay default");
    }

    // Writing twice must be stable (the GUI compares documents for dirty state).
    check(sbp::settings_to_json(source) == text, "serialisation is deterministic");

    // ---- tolerance for hand-edited documents
    {
        auto partial = sbp::settings_from_json(R"({"spp": 8, "unknown_field": {"a": 1}})");
        check(partial.ok(), "unknown fields are ignored");
        if (partial.ok()) {
            check(partial.value().spp == 8, "known fields are applied");
            check(partial.value().width == sbp::RenderSettings{}.width,
                  "missing fields keep the struct default");
        }
        auto clamped = sbp::settings_from_json(R"({"width": 100000, "spp": 999, "exposure": 99})");
        check(clamped.ok(), "out-of-range values still parse");
        if (clamped.ok()) {
            check(clamped.value().width <= 8192, "width is clamped into range");
            check(clamped.value().spp >= 1 && clamped.value().spp <= 64, "spp is clamped");
            check(clamped.value().exposure <= 8.0f, "exposure is clamped");
        }
    }

    // ---- rejection paths
    {
        auto broken = sbp::settings_from_json("{ not json");
        check(!broken.ok() && broken.error().code == sbp::ErrorCode::ParseError,
              "malformed JSON is a ParseError");
        auto array = sbp::settings_from_json("[1, 2, 3]");
        check(!array.ok() && array.error().code == sbp::ErrorCode::ParseError,
              "a non-object document is rejected");
        auto newer = sbp::settings_from_json(R"({"settings_version": 99})");
        check(!newer.ok() && newer.error().code == sbp::ErrorCode::Unsupported,
              "a newer settings_version is refused instead of guessed at");
    }

    // ---- equality helper: the GUI uses it for dirty state and the preset panel
    {
        sbp::RenderSettings a = source;
        sbp::RenderSettings b = source;
        check(sbp::settings_equal(a, b), "identical settings compare equal");
        b.lighting.key_azimuth_deg += 1.0f;
        check(!sbp::settings_equal(a, b), "a changed knob breaks equality");
    }

    // ---- file roundtrip
    {
        const fs::path path = fs::temp_directory_path() / "sbp_settings_test.json";
        check(sbp::save_settings_file(source, path.string()).ok(), "settings file is written");
        auto loaded = sbp::load_settings_file(path.string());
        check(loaded.ok(), "settings file is read back");
        if (loaded.ok()) {
            check(loaded.value().width == source.width &&
                      loaded.value().lighting.key_azimuth_deg ==
                          source.lighting.key_azimuth_deg,
                  "file roundtrip preserves values");
        }
        std::error_code ec;
        fs::remove(path, ec);
        check(!sbp::load_settings_file((path.string() + ".missing")).ok(),
              "a missing settings file reports an error");
    }

    if (g_failures == 0) {
        std::printf("\nall settings checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}
