// SPDX-License-Identifier: MIT
//
// Preset contract: metadata wrapper, legacy (bare settings) documents, name
// sanitisation and scope resolution. The GUI, the CLI and (later) the MCP server
// all read these files, so the rules live in one tested place.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "sbp/render/preset.hpp"
#include "sbp/render/settings_io.hpp"
#include "test_scratch.hpp"

namespace fs = std::filesystem;
using sbp::test::scratch_dir;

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

void write_file(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

sbp::RenderSettings sample_settings() {
    sbp::RenderSettings settings;
    settings.width = 1024;
    settings.height = 768;
    settings.spp = 25;
    settings.tonemap = sbp::Tonemap::Agx;
    settings.exposure = -0.5f;
    settings.camera.yaw_deg = 12.0f;
    settings.camera.fov_y_deg = 26.0f;
    settings.background = sbp::BgMode::Solid;
    settings.lighting.key_azimuth_deg = -95.0f;
    settings.lighting.envmap_path = "/library/base/studio.exr";
    return settings;
}

}  // namespace

int main() {
    const fs::path root = scratch_dir("sbp_preset_test");
    std::error_code ec;
    fs::remove_all(root, ec);

    // ---- metadata roundtrip
    {
        const fs::path path = root / "user" / "studio.json";
        sbp::PresetDocument source;
        source.name = "Studio soft";
        source.description = "two softboxes, warm key";
        source.author = "dunhou";
        source.created = "2026-12-08T00:00:00Z";
        source.settings = sample_settings();

        const auto saved = sbp::save_preset_file(source, path.string());
        check(saved.ok(), "preset file is written");

        auto loaded = sbp::load_preset_file(path.string());
        check(loaded.ok(), "preset file is read back");
        if (loaded.ok()) {
            const sbp::PresetDocument& doc = loaded.value();
            check(doc.name == source.name && doc.description == source.description,
                  "name and description survive");
            check(doc.author == source.author && doc.created == source.created,
                  "author and timestamp survive");
            check(!doc.legacy, "a written preset is not legacy");
            check(doc.settings.width == 1024 && doc.settings.spp == 25 &&
                      doc.settings.camera.fov_y_deg == 26.0f,
                  "settings payload survives");
            check(sbp::settings_equal(doc.settings, source.settings),
                  "settings_equal accepts the roundtripped document");
            check(doc.settings.background == sbp::BgMode::Solid, "boolean knobs survive");
        }

        // Saving over an existing file must replace it, not append.
        source.description = "revised";
        check(sbp::save_preset_file(source, path.string()).ok(), "preset is overwritten");
        auto reloaded = sbp::load_preset_file(path.string());
        check(reloaded.ok() && reloaded.value().description == "revised",
              "overwrite replaces the content");
    }

    // ---- legacy document (plain RenderSettings, what the first GUI wrote)
    {
        sbp::RenderSettings legacy = sample_settings();
        legacy.spp = 4;
        const fs::path path = root / "legacy" / "old_look.json";
        write_file(path, sbp::settings_to_json(legacy));

        auto loaded = sbp::load_preset_file(path.string());
        check(loaded.ok(), "a bare settings document still loads as a preset");
        if (loaded.ok()) {
            check(loaded.value().legacy, "legacy documents are flagged");
            check(loaded.value().name == "old_look", "legacy name falls back to the file stem");
            check(loaded.value().settings.spp == 4, "legacy settings are honoured");
        }
    }

    // ---- rejection paths
    {
        auto broken = sbp::preset_from_json("{ not json");
        check(!broken.ok() && broken.error().code == sbp::ErrorCode::ParseError,
              "malformed preset JSON is a ParseError");
        auto array = sbp::preset_from_json("[1, 2]");
        check(!array.ok(), "a non-object preset is rejected");
        auto newer = sbp::preset_from_json(R"({"preset_version": 9, "settings": {}})");
        check(!newer.ok() && newer.error().code == sbp::ErrorCode::Unsupported,
              "a newer preset_version is refused");
        auto missing = sbp::load_preset_file((root / "nope.json").string());
        check(!missing.ok(), "a missing preset reports an error");
    }

    // ---- name sanitisation
    {
        check(sbp::sanitise_preset_name("a/b\\c:d") == "a-b-c-d", "separators become '-'");
        check(sbp::sanitise_preset_name("") == "preset", "an empty name falls back");
        check(sbp::sanitise_preset_name("   ") == "preset", "a blank name falls back");
        check(sbp::sanitise_preset_name("../etc/passwd") == "etc-passwd",
              "path traversal cannot escape the preset directory");
        check(sbp::sanitise_preset_name("con") == "con_preset", "device names are escaped");
        check(sbp::sanitise_preset_name("影棚 柔和") == "影棚 柔和", "UTF-8 names are kept");

        const std::string long_name = [] {
            std::string text;
            for (int i = 0; i < 40; ++i) text += "柔";   // 3 bytes each
            return text;
        }();
        const std::string trimmed = sbp::sanitise_preset_name(long_name);
        check(trimmed.size() <= 64, "long names are capped");
        check(trimmed.size() % 3 == 0, "truncation does not split a UTF-8 sequence");
    }

    // ---- scope resolution: the most specific file wins a name collision
    {
        sbp::PresetDocument doc;
        doc.name = "shared";
        doc.settings = sample_settings();
        const fs::path bundled = root / "scope" / "app" / "Presets";
        const fs::path user = root / "scope" / "user";
        const fs::path material = root / "scope" / "materials" / "plank";
        check(sbp::save_preset_file(doc, (bundled / "shared.json").string()).ok(), "bundled preset");
        check(sbp::save_preset_file(doc, (user / "shared.json").string()).ok(), "user preset");
        check(sbp::save_preset_file(doc, (material / "preset.json").string()).ok(),
              "folder preset");

        sbp::PresetDocument only_user;
        only_user.name = "warm";
        only_user.settings = sample_settings();
        check(sbp::save_preset_file(only_user, (user / "warm.json").string()).ok(),
              "user-only preset");

        const std::vector<sbp::PresetRoot> roots = {
            {bundled.string(), sbp::PresetScope::Bundled},
            {user.string(), sbp::PresetScope::User},
            {material.string(), sbp::PresetScope::MaterialFolder},
        };
        const auto entries = sbp::list_presets(roots);
        check(entries.size() == 2, "duplicate names collapse to one entry");

        bool found_shared = false;
        bool found_warm = false;
        for (const auto& info : entries) {
            if (info.name == "shared") {
                found_shared = true;
                check(info.scope == sbp::PresetScope::MaterialFolder,
                      "the material folder wins the name collision");
                check(info.error.empty(), "the winning entry parses");
            }
            if (info.name == "warm") {
                found_warm = true;
                check(info.scope == sbp::PresetScope::User, "user scope is reported");
            }
        }
        check(found_shared && found_warm, "both presets are listed");

        auto by_name = sbp::resolve_preset("warm", roots);
        check(by_name.ok(), "resolve_preset finds a preset by name");

        // Display names need not match the file stem: users type what they see.
        sbp::PresetDocument renamed;
        renamed.name = "Studio soft";
        renamed.settings = sample_settings();
        check(sbp::save_preset_file(renamed, (user / "soft_studio.json").string()).ok(),
              "preset with a display name differing from its file stem");
        auto by_display = sbp::resolve_preset("Studio soft", roots);
        check(by_display.ok(), "resolve_preset accepts the display name");
        auto by_path = sbp::resolve_preset((material / "preset.json").string(), roots);
        check(by_path.ok(), "resolve_preset accepts an explicit path");
        auto unknown = sbp::resolve_preset("does-not-exist", roots);
        check(!unknown.ok() && unknown.error().code == sbp::ErrorCode::NotFound,
              "an unknown preset name is NotFound");
    }

    // ---- import normalises the name and the schema
    {
        const fs::path source = root / "incoming" / "weird name.json";
        sbp::RenderSettings bare = sample_settings();
        write_file(source, sbp::settings_to_json(bare));

        const fs::path destination_dir = root / "imported";
        auto imported = sbp::import_preset_file(source.string(), destination_dir.string());
        check(imported.ok(), "a foreign settings file imports");
        if (imported.ok()) {
            check(fs::is_regular_file(imported.value()), "the imported file exists");
            auto reloaded = sbp::load_preset_file(imported.value());
            check(reloaded.ok() && !reloaded.value().legacy,
                  "import rewrites the file with preset metadata");
            check(reloaded.ok() && reloaded.value().settings.spp == bare.spp,
                  "import preserves the settings");
        }
        auto missing = sbp::import_preset_file((root / "nope.json").string(),
                                               destination_dir.string());
        check(!missing.ok(), "importing a missing file reports an error");
    }

    // ---- material folders: sidecars are not presets, and both the library root
    // and the detected set folder are searched
    {
        const fs::path library = root / "library";
        const fs::path textures = library / "textures";
        sbp::PresetDocument look;
        look.name = "Library look";
        look.settings = sample_settings();
        check(sbp::save_preset_file(look, (library / "preset.json").string()).ok(),
              "preset next to the library root");
        write_file(textures / "plank_01.pbr.json", R"({"name": "plank", "maps": []})");

        const auto roots = sbp::preset_roots("/nonexistent-app-dir",
                                             {textures.string(), library.string()});
        const auto entries = sbp::list_presets(roots);
        bool saw_look = false;
        bool saw_sidecar = false;
        for (const auto& info : entries) {
            if (info.name == "Library look") saw_look = true;
            if (info.path.find(".pbr.json") != std::string::npos) saw_sidecar = true;
        }
        check(saw_look, "the folder preset is listed");
        check(!saw_sidecar, ".pbr.json sidecars are not treated as presets");

        const auto user_roots =
            sbp::preset_roots("/nonexistent-app-dir", std::vector<std::string>{});
        bool user_root_present = false;
        for (const auto& root_entry : user_roots) {
            if (root_entry.scope == sbp::PresetScope::User) user_root_present = true;
        }
        check(user_root_present, "the user preset directory is always searched");
    }

    fs::remove_all(root, ec);

    if (g_failures == 0) {
        std::printf("\nall preset checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}
