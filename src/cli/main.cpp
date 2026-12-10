// SPDX-License-Identifier: MIT
//
// sbp-cli: command-line front end.
//
// Commands: detect | render | batch | presets | backends | version
// Lighting knobs mirror the reference PBR viewer (key azimuth/elevation/intensity,
// ambient fill) and extend it with an analytic studio environment. A preset
// supplies the base look; only flags that were actually passed override it.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <cstdint>
#endif

#include "nlohmann/json.hpp"
#include "sbp/api.hpp"
#include "sbp/core/paths.hpp"
#include "sbp/render/backend.hpp"
#include "sbp/render/output_name.hpp"
#include "sbp/render/preset.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 1;
constexpr int kExitRuntime = 2;

void print_usage() {
    std::printf(
        "%s %s - lightweight shader-ball preview generator for PBR texture sets\n"
        "\n"
        "USAGE\n"
        "  sbp <command> [path] [options]\n"
        "\n"
        "COMMANDS\n"
        "  detect <dir>        Scan a texture library, write .pbr.json sidecars\n"
        "  render <dir|json>   Render one shader-ball preview\n"
        "  batch <dir>         Render every detected material set\n"
        "  presets [dir]       List presets visible to this binary\n"
        "  backends            List usable render backends\n"
        "  version             Print version and build info\n"
        "\n"
        "PRESETS\n"
        "  --preset <name|file> Base look from a preset (flags below still override)\n"
        "                       Searched: <exe>/Presets, <dir>/preset.json,\n"
        "                       ~/Library/Application Support/ShaderBallPreview/presets\n"
        "\n"
        "OUTPUT\n"
        "  --out <path>        Output file or directory (default: renders/)\n"
        "  --beside            Write each batch preview next to its .pbr.json\n"
        "                      (ignores --out; batch default name {set_name}_preview{ext})\n"
        "  --format <name>     Generated-name container: png|jpg|exr|bmp|webp (default png)\n"
        "  --filename <pat>    Filename pattern; tokens below (default: see docs)\n"
        "  --tag <label>       Stamp a free-form label into the generated name\n"
        "  --git-sha           Also stamp this build's git revision\n"
        "  --tag-prefix        Put the stamp before the set name (default: after)\n"
        "  Name tokens: {set_name} {profile} {w} {h} {tag} {git_sha} {stamp} {ext}\n"
        "  --width <px>        Preview width  (default 512)\n"
        "  --height <px>       Preview height (default 512)\n"
        "  --spp <n>           Samples per pixel, 1..64 (default 16)\n"
        "  --workers <n>       Batch worker threads (default: min(hw, 4))\n"
        "  --max-in-flight <n> Materials prepared at once (default: 2, 0 = workers)\n"
        "  --no-skip           Re-render even when the output file exists\n"
        "  --stop-on-error     Stop scheduling after the first failure\n"
        "  --json              Machine-readable JSON on stdout\n"
        "  --quiet             Suppress per-set chatter\n"
        "\n"
        "LIGHTING (studio rig)\n"
        "  --key-azimuth <deg>   Key light azimuth, 0 = +X, 90 = +Z (default -15)\n"
        "  --key-elevation <deg> Key light elevation, -90..90     (default 45)\n"
        "  --key-intensity <f>   Key light intensity, 0..10       (default 1.8)\n"
        "  --key-color <hex>     Key light tint (linearised)      (default FFFFFF)\n"
        "  --key-size <deg>      Key source angular radius        (default 30)\n"
        "  --fill-intensity <f>  Fill intensity                   (default 1.4)\n"
        "  --fill-color <hex>    Fill tint                        (default D7E3EC)\n"
        "  --rim-intensity <f>   Rim softbox multiplier           (default 0.4)\n"
        "  --ambient <f>         Flat ambient on the diffuse term (default 0.35)\n"
        "  --envmap <path>       Equirect HDR/EXR/PNG environment (default analytic)\n"
        "  --env-intensity <f>   Image-based light multiplier     (default 0)\n"
        "  --env-rotation <deg>  Rotate the environment/lobes     (default 0)\n"
        "  --tiling <f>          UV repeats across the ball       (default 3)\n"
        "  --exposure <stops>    Exposure in stops                (default 1.4)\n"
        "  --tonemap <name>      aces|agx|reinhard|linear         (default agx)\n"
        "  --bg <mode>           transparent|solid                 (default transparent)\n"
        "  --bg-color <hex>      Backdrop colour for solid mode   (default 181818)\n"
        "  --normal-strength <f> Normal map strength              (default 1.0)\n"
        "  --height-strength <f> Displacement bump strength       (default 0.15)\n"
        "\n"
        "CAMERA\n"
        "  --camera-yaw <deg>    Orbit azimuth                      (default 0)\n"
        "  --camera-pitch <deg>  Orbit elevation                    (default 8)\n"
        "  --distance <f>        Distance scale                     (default 0.85)\n"
        "  --fov <deg>           Vertical field of view             (default 32)\n"
        "\n"
        "DETECTION / BACKEND\n"
        "  --max-depth <n>     Directory recursion depth, 0..64 (default: 3)\n"
        "  --refresh           Ignore cached .pbr.json and re-detect\n"
        "  --no-cache          Do not read or write sidecars\n"
        "  --backend <name>    metal|d3d12|cpu (default: auto, GPU first)\n"
        "  -h, --help          Show this help\n",
        sbp::kProjectName, sbp::kVersion);
}

struct Args {
    std::string command;
    std::vector<std::string> positional;
    std::string out;
    std::string format_name;
    std::string filename_pattern;
    std::string tag;
    std::string backend;
    std::string tonemap;
    std::string bg;
    std::string bg_color;
    int width = 512;
    int height = 512;
    int spp = 16;
    int workers = 0;
    int max_in_flight = 2;
    int max_depth = 3;
    float key_azimuth = 40.0f;
    float key_elevation = 35.0f;
    float key_intensity = 1.5f;
    float fill_intensity = 0.3f;
    float env_intensity = 1.0f;
    float env_rotation = 0.0f;
    float tiling = 2.0f;
    float exposure = 0.0f;
    float normal_strength = 1.0f;
    float height_strength = 0.35f;
    std::string envmap;
    std::string key_color;
    std::string fill_color;
    std::string preset;
    float rim_intensity = 1.0f;
    float key_size = 3.0f;
    float ambient = 0.0f;
    float camera_yaw = 0.0f;
    float camera_pitch = 8.0f;
    float distance = 1.0f;
    float fov = 32.0f;
    bool refresh = false;
    bool no_cache = false;
    bool no_skip = false;
    bool stop_on_error = false;
    bool beside = false;
    bool json = false;
    bool quiet = false;
    bool git_sha = false;
    bool tag_prefix = false;
    std::vector<std::string> given;   // flags actually present on the command line
};

bool parse_args(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s requires a value\n", name);
                std::exit(kExitUsage);
            }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") {
            print_usage();
            std::exit(kExitOk);
        } else if (a == "--out") {
            args.out = next("--out");
        } else if (a == "--format") {
            args.format_name = next("--format");
        } else if (a == "--filename") {
            args.filename_pattern = next("--filename");
        } else if (a == "--tag") {
            args.tag = next("--tag");
        } else if (a == "--backend") {
            args.backend = next("--backend");
        } else if (a == "--tonemap") {
            args.tonemap = next("--tonemap");
        } else if (a == "--bg") {
            args.bg = next("--bg");
        } else if (a == "--bg-color") {
            args.bg_color = next("--bg-color");
        } else if (a == "--width") {
            args.width = std::stoi(next("--width"));
        } else if (a == "--height") {
            args.height = std::stoi(next("--height"));
        } else if (a == "--spp") {
            args.spp = std::stoi(next("--spp"));
        } else if (a == "--workers") {
            args.workers = std::stoi(next("--workers"));
        } else if (a == "--max-in-flight") {
            args.max_in_flight = std::stoi(next("--max-in-flight"));
        } else if (a == "--max-depth") {
            args.max_depth = std::clamp(std::stoi(next("--max-depth")), 0, 64);
        } else if (a == "--key-azimuth") {
            args.key_azimuth = std::stof(next("--key-azimuth"));
        } else if (a == "--key-elevation") {
            args.key_elevation = std::stof(next("--key-elevation"));
        } else if (a == "--key-intensity") {
            args.key_intensity = std::stof(next("--key-intensity"));
        } else if (a == "--fill-intensity") {
            args.fill_intensity = std::stof(next("--fill-intensity"));
        } else if (a == "--env-intensity") {
            args.env_intensity = std::stof(next("--env-intensity"));
        } else if (a == "--env-rotation") {
            args.env_rotation = std::stof(next("--env-rotation"));
        } else if (a == "--tiling") {
            args.tiling = std::stof(next("--tiling"));
        } else if (a == "--exposure") {
            args.exposure = std::stof(next("--exposure"));
        } else if (a == "--normal-strength") {
            args.normal_strength = std::stof(next("--normal-strength"));
        } else if (a == "--height-strength") {
            args.height_strength = std::stof(next("--height-strength"));
        } else if (a == "--camera-yaw") {
            args.camera_yaw = std::stof(next("--camera-yaw"));
        } else if (a == "--camera-pitch") {
            args.camera_pitch = std::stof(next("--camera-pitch"));
        } else if (a == "--distance") {
            args.distance = std::stof(next("--distance"));
        } else if (a == "--fov") {
            args.fov = std::stof(next("--fov"));
        } else if (a == "--preset") {
            args.preset = next("--preset");
        } else if (a == "--envmap") {
            args.envmap = next("--envmap");
        } else if (a == "--key-color") {
            args.key_color = next("--key-color");
        } else if (a == "--fill-color") {
            args.fill_color = next("--fill-color");
        } else if (a == "--rim-intensity") {
            args.rim_intensity = std::stof(next("--rim-intensity"));
        } else if (a == "--key-size") {
            args.key_size = std::stof(next("--key-size"));
        } else if (a == "--ambient") {
            args.ambient = std::stof(next("--ambient"));
        } else if (a == "--refresh") {
            args.refresh = true;
        } else if (a == "--no-cache") {
            args.no_cache = true;
        } else if (a == "--no-skip") {
            args.no_skip = true;
        } else if (a == "--stop-on-error") {
            args.stop_on_error = true;
        } else if (a == "--beside") {
            args.beside = true;
        } else if (a == "--json") {
            args.json = true;
        } else if (a == "--quiet") {
            args.quiet = true;
        } else if (a == "--git-sha") {
            args.git_sha = true;
        } else if (a == "--tag-prefix") {
            args.tag_prefix = true;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%s'\n", a.c_str());
            return false;
        } else {
            if (args.command.empty()) args.command = a;
            else args.positional.push_back(a);
        }
        // Remember what was passed explicitly: a preset supplies everything else.
        if (a.size() >= 2 && a[0] == '-' && a[1] == '-') args.given.push_back(a);
    }
    return true;
}

/// sRGB hex (#RRGGBB or RRGGBB) -> linear radiance, matching how lighting tints
/// are authored in DCC tools.
bool parse_hex_linear(const std::string& text, float out[3]) {
    std::string hex = text;
    if (!hex.empty() && hex[0] == '#') hex.erase(0, 1);
    if (hex.size() != 6) return false;
    unsigned int value = 0;
    if (std::sscanf(hex.c_str(), "%x", &value) != 1) return false;
    auto to_linear = [](float c) {
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    };
    for (int i = 0; i < 3; ++i) {
        const unsigned int channel = (value >> (16 - 8 * i)) & 0xFFu;
        out[i] = to_linear(static_cast<float>(channel) / 255.0f);
    }
    return true;
}

sbp::DetectOptions detect_options(const Args& args) {
    sbp::DetectOptions options;
    options.max_depth = args.max_depth;
    if (args.refresh) options.cache = sbp::CachePolicy::Refresh;
    if (args.no_cache) options.cache = sbp::CachePolicy::Disabled;
    return options;
}

std::string executable_directory() {
#if defined(__APPLE__)
    char raw[4096];
    std::uint32_t size = sizeof(raw);
    if (_NSGetExecutablePath(raw, &size) == 0) {
        std::error_code ec;
        const fs::path resolved = fs::weakly_canonical(fs::path(raw), ec);
        return (ec ? fs::path(raw) : resolved).parent_path().string();
    }
#elif defined(__linux__)
    std::error_code ec;
    const fs::path link = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) return link.parent_path().string();
#endif
    std::error_code ec;
    return fs::current_path(ec).string();
}

std::string material_directory(const Args& args) {
    if (args.positional.empty()) return {};
    std::error_code ec;
    const fs::path path = args.positional.front();
    return fs::is_directory(path, ec) ? path.string() : path.parent_path().string();
}

std::vector<sbp::PresetRoot> preset_roots_for(const Args& args) {
    const std::string directory = material_directory(args);
    const std::vector<std::string> material_dirs =
        directory.empty() ? std::vector<std::string>{} : std::vector<std::string>{directory};
    return sbp::preset_roots(executable_directory(), material_dirs);
}

/// Preset first, then only the flags that were actually passed. Anything not on
/// the command line keeps the value the preset (or the struct default) supplied,
/// so `--preset studio --spp 64` changes exactly one knob.
sbp::RenderSettings render_settings(const Args& args) {
    sbp::RenderSettings settings;
    if (!args.preset.empty()) {
        const auto roots = preset_roots_for(args);
        auto resolved = sbp::resolve_preset(args.preset, roots);
        if (!resolved.ok()) {
            std::fprintf(stderr, "error: %s\n", resolved.error().message.c_str());
            std::exit(kExitRuntime);
        }
        auto loaded = sbp::load_preset_file(resolved.value());
        if (!loaded.ok()) {
            std::fprintf(stderr, "error: preset %s: %s\n", resolved.value().c_str(),
                         loaded.error().message.c_str());
            std::exit(kExitRuntime);
        }
        settings = loaded.value().settings;
        if (!args.quiet && !args.json) {
            std::fprintf(stderr, "note: preset '%s' (%s)\n", loaded.value().name.c_str(),
                         resolved.value().c_str());
        }
    }

    const auto given = [&args](const char* flag) {
        return std::find(args.given.begin(), args.given.end(), flag) != args.given.end();
    };
    if (given("--width")) settings.width = static_cast<std::uint32_t>(std::max(args.width, 16));
    if (given("--height")) settings.height = static_cast<std::uint32_t>(std::max(args.height, 16));
    if (given("--spp")) settings.spp = static_cast<std::uint32_t>(std::clamp(args.spp, 1, 64));
    if (given("--tiling")) settings.tiling = args.tiling;
    if (given("--exposure")) settings.exposure = args.exposure;
    if (given("--normal-strength")) settings.normal_strength = args.normal_strength;
    if (given("--height-strength")) settings.height_strength = args.height_strength;
    if (given("--camera-yaw")) settings.camera.yaw_deg = args.camera_yaw;
    if (given("--camera-pitch")) settings.camera.pitch_deg = args.camera_pitch;
    if (given("--distance")) settings.camera.distance_scale = args.distance;
    if (given("--fov")) settings.camera.fov_y_deg = args.fov;
    if (given("--key-azimuth")) settings.lighting.key_azimuth_deg = args.key_azimuth;
    if (given("--key-elevation")) settings.lighting.key_elevation_deg = args.key_elevation;
    if (given("--key-intensity")) settings.lighting.key_intensity = args.key_intensity;
    if (given("--fill-intensity")) settings.lighting.fill_intensity = args.fill_intensity;
    if (given("--env-intensity")) settings.lighting.env_intensity = args.env_intensity;
    if (given("--env-rotation")) settings.lighting.env_rotation_deg = args.env_rotation;
    if (given("--envmap")) {
        settings.lighting.envmap_path = args.envmap;
        // Picking a map is an explicit request to see it; the new default
        // env_intensity (0, polyhaven-preview look) would hide it otherwise.
        if (!given("--env-intensity")) settings.lighting.env_intensity = 1.0f;
    }
    if (given("--rim-intensity")) settings.lighting.rim_intensity = args.rim_intensity;
    if (given("--key-size")) settings.lighting.key_size_deg = args.key_size;
    if (given("--ambient")) settings.lighting.ambient = args.ambient;

    if (given("--key-color") &&
        !parse_hex_linear(args.key_color, settings.lighting.key_color)) {
        std::fprintf(stderr, "warn: --key-color expects RRGGBB, ignoring\n");
    }
    if (given("--fill-color") &&
        !parse_hex_linear(args.fill_color, settings.lighting.fill_color)) {
        std::fprintf(stderr, "warn: --fill-color expects RRGGBB, ignoring\n");
    }

    if (given("--tonemap")) {
        if (args.tonemap == "agx") settings.tonemap = sbp::Tonemap::Agx;
        else if (args.tonemap == "reinhard") settings.tonemap = sbp::Tonemap::Reinhard;
        else if (args.tonemap == "linear") settings.tonemap = sbp::Tonemap::Linear;
        else settings.tonemap = sbp::Tonemap::Aces;
    }

    if (given("--bg")) {
        if (args.bg == "transparent") {
            settings.background = sbp::BgMode::Transparent;
        } else if (args.bg == "solid") {
            settings.background = sbp::BgMode::Solid;
        } else {
            std::fprintf(stderr, "warn: --bg expects transparent|solid, got '%s'\n",
                         args.bg.c_str());
        }
    }

    if (given("--bg-color")) {
        unsigned int rgb = 0;
        std::sscanf(args.bg_color.c_str(), "%x", &rgb);
        settings.bg_color[0] = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
        settings.bg_color[1] = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
        settings.bg_color[2] = static_cast<float>(rgb & 0xFF) / 255.0f;
    }
    return settings;
}

/// Resolve --format, build the {tag}/{git_sha} stamp and return the pattern
/// that generated output names should use. An explicit --filename wins as-is;
/// an explicit --out with a file extension wins for that one file (callers
/// handle it separately), so this only governs *generated* names.
struct OutputNamePlan {
    sbp::OutputFormat format = sbp::OutputFormat::Png;
    std::string extension;
    std::string tag;
    std::string git_sha;
    std::string pattern;
};

/// `base` is the default without a stamp: "{set_name}{ext}" for render,
/// "{set_name}_preview{ext}" for batch. When a stamp is requested and the
/// caller did not pass --filename, inject it next to {set_name}.
OutputNamePlan output_name_plan(const Args& args, const char* base_pattern) {
    OutputNamePlan plan;
    if (!args.format_name.empty() &&
        !sbp::output_format_from_name(args.format_name, plan.format)) {
        std::fprintf(stderr,
                     "warn: --format expects png|jpg|jpeg|exr|bmp|webp, got '%s'\n",
                     args.format_name.c_str());
    }
    plan.extension = std::string(sbp::output_format_extension(plan.format));
    plan.tag = args.tag;
    if (args.git_sha) {
        plan.git_sha = sbp::version_info().git_sha;
        if (plan.git_sha == "unknown") plan.git_sha.clear();
    }

    const std::string stamp = sbp::output_stamp(plan.tag, plan.git_sha);
    if (!args.filename_pattern.empty()) {
        plan.pattern = args.filename_pattern;
    } else if (!stamp.empty()) {
        const std::string injected = args.tag_prefix
            ? std::string("{stamp}_{set_name}")
            : std::string("{set_name}_{stamp}");
        std::string pattern(base_pattern);
        const std::size_t at = pattern.find("{set_name}");
        pattern.replace(at, std::string("{set_name}").size(), injected);
        plan.pattern = pattern;
    } else {
        plan.pattern = base_pattern;
    }
    return plan;
}

sbp::OutputNameFields output_name_fields(const sbp::MaterialSet& material,
                                         const sbp::RenderSettings& settings,
                                         const OutputNamePlan& plan) {
    sbp::OutputNameFields fields;
    fields.set_name = material.name;
    fields.profile_id = material.profile_id;
    fields.tag = plan.tag;
    fields.git_sha = plan.git_sha;
    fields.width = settings.width;
    fields.height = settings.height;
    fields.extension = plan.extension;
    return fields;
}

sbp::BackendSelection backend_selection(const Args& args, bool& explicit_backend) {
    sbp::BackendSelection selection;
    explicit_backend = !args.backend.empty();
    if (explicit_backend) {
        selection.preference = {args.backend};
        selection.allow_cpu_fallback = args.backend == "cpu";
    }
    return selection;
}

json set_to_json(const sbp::MaterialSet& set) {
    json maps = json::array();
    for (const auto& binding : set.maps) {
        maps.push_back({{"role", sbp::to_string(binding.role)},
                        {"path", binding.relative_path},
                        {"colorspace", sbp::to_string(binding.colorspace)},
                        {"confidence", binding.confidence},
                        {"rule", binding.matched_rule},
                        {"channel", binding.channel_mask == 0xF ? "RGB"
                                    : binding.channel_mask == 0x1 ? "R"
                                    : binding.channel_mask == 0x2 ? "G"
                                    : binding.channel_mask == 0x4 ? "B"
                                                                  : "A"}});
    }
    return json{{"id", set.id},
                {"name", set.name},
                {"source_dir", set.source_dir},
                {"profile", set.profile_id},
                {"model", sbp::to_string(set.model)},
                {"confidence", set.confidence},
                {"sidecar", set.sidecar_path},
                {"maps", maps},
                {"warnings", set.warnings}};
}

void print_set(const sbp::MaterialSet& set, bool quiet) {
    std::printf("%s  conf=%.2f  %s\n", set.name.c_str(),
                static_cast<double>(set.confidence), sbp::to_string(set.model));
    if (quiet) return;
    for (const auto& binding : set.maps) {
        std::printf("    %-18s %-46s %-7s %.2f  %s\n", sbp::to_string(binding.role),
                    binding.relative_path.c_str(), sbp::to_string(binding.colorspace),
                    static_cast<double>(binding.confidence), binding.matched_rule.c_str());
    }
    for (const auto& warning : set.warnings) {
        std::printf("    ! %s\n", warning.c_str());
    }
}

int cmd_presets(const Args& args) {
    const auto roots = preset_roots_for(args);
    const auto entries = sbp::list_presets(roots);
    if (args.json) {
        json list = json::array();
        for (const auto& info : entries) {
            list.push_back({{"name", info.name},
                            {"id", info.id},
                            {"scope", sbp::to_string(info.scope)},
                            {"path", info.path},
                            {"description", info.description},
                            {"author", info.author},
                            {"legacy", info.legacy},
                            {"error", info.error}});
        }
        std::printf("%s\n", json{{"presets", list}}.dump(2).c_str());
        return entries.empty() ? kExitRuntime : kExitOk;
    }
    if (entries.empty()) {
        std::printf("no presets found; searched:\n");
        for (const auto& root : roots) {
            std::printf("  %-8s %s\n", sbp::to_string(root.scope), root.directory.c_str());
        }
        return kExitRuntime;
    }
    for (const auto& info : entries) {
        std::printf("%-22s %-8s %s\n", info.name.c_str(), sbp::to_string(info.scope),
                    info.path.c_str());
        if (!info.error.empty()) {
            std::printf("    ! %s\n", info.error.c_str());
        } else if (!info.description.empty()) {
            std::printf("    %s\n", info.description.c_str());
        }
    }
    std::printf("\n%zu preset(s); save new ones in %s\n", entries.size(),
                sbp::user_presets_dir().c_str());
    return kExitOk;
}

int cmd_detect(const Args& args) {
    auto report = sbp::detect_folder(args.positional.front(), detect_options(args));
    if (!report.ok()) {
        std::fprintf(stderr, "error: %s (%s)\n", report.error().message.c_str(),
                     report.error().context.c_str());
        return kExitRuntime;
    }
    const auto& value = report.value();
    if (args.json) {
        json sets = json::array();
        for (const auto& set : value.sets) sets.push_back(set_to_json(set));
        json out{{"sets", sets},
                 {"stats", {{"files_scanned", value.stats.files_scanned},
                            {"sets_found", value.stats.sets_found},
                            {"sidecar_hits", value.stats.sidecar_hits},
                            {"sidecar_misses", value.stats.sidecar_misses},
                            {"directories_depth_limited",
                             value.stats.directories_depth_limited},
                            {"elapsed_ms", value.stats.elapsed_ms}}},
                 {"warnings", value.warnings}};
        std::printf("%s\n", out.dump(2).c_str());
    } else {
        for (const auto& set : value.sets) print_set(set, args.quiet);
        std::printf("\n%d set(s) from %zu file(s); sidecar hits=%zu, %.2f ms\n",
                    static_cast<int>(value.stats.sets_found), value.stats.files_scanned,
                    value.stats.sidecar_hits, value.stats.elapsed_ms);
        for (const auto& warning : value.warnings) {
            std::fprintf(stderr, "warn: %s\n", warning.c_str());
        }
    }
    return value.sets.empty() ? kExitRuntime : kExitOk;
}

bool load_material(const Args& args, sbp::MaterialSet& set, std::string& error) {
    const std::string path = args.positional.front();
    if (path.size() > 9 && path.compare(path.size() - 9, 9, ".pbr.json") == 0) {
        auto cached = sbp::read_sidecar(path);
        if (!cached.ok()) {
            error = cached.error().message;
            return false;
        }
        set = std::move(cached.value());
        return true;
    }

    auto report = sbp::detect_folder(path, detect_options(args));
    if (!report.ok()) {
        error = report.error().message;
        return false;
    }
    if (report.value().sets.empty()) {
        error = "no material set detected in " + path;
        return false;
    }
    // Prefer the set whose name matches the directory; otherwise take the
    // highest-confidence set. Cache-pass sets are pushed first, so a stale
    // low-confidence sidecar must not shadow a fresh full re-detection.
    set = report.value().sets.front();
    const std::string dir_name = fs::path(path).filename().string();
    bool matched_name = false;
    for (auto& candidate : report.value().sets) {
        if (candidate.name == dir_name || candidate.source_dir == path) {
            set = candidate;
            matched_name = true;
            break;
        }
    }
    if (!matched_name) {
        for (auto& candidate : report.value().sets) {
            if (candidate.confidence > set.confidence) set = candidate;
        }
    }
    return true;
}

int cmd_render(const Args& args) {
    sbp::MaterialSet material;
    std::string error;
    if (!load_material(args, material, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return kExitRuntime;
    }

    sbp::RenderSettings settings = render_settings(args);
    const OutputNamePlan plan = output_name_plan(args, "{set_name}{ext}");
    auto generated_name = [&]() {
        const auto fields = output_name_fields(material, settings, plan);
        std::string file = sbp::format_output_name(plan.pattern, fields);
        if (!fs::path(file).has_extension()) file += plan.extension;
        return file;
    };
    std::string out_path = args.out;
    if (out_path.empty()) {
        std::error_code ec;
        fs::create_directories("renders", ec);
        out_path = (fs::path("renders") / generated_name()).string();
    } else {
        std::error_code ec;
        if (fs::is_directory(out_path, ec) || out_path.back() == '/') {
            out_path = (fs::path(out_path) / generated_name()).string();
        }
        // A bare --out path with no extension gets the plan's default extension
        // so `sbp render foo --out bar --format webp` writes `bar.webp`.
        if (!fs::path(out_path).has_extension()) out_path += plan.extension;
    }

    sbp::PreviewRequest request;
    request.material = material;
    request.settings = settings;
    request.output_path = out_path;

    bool explicit_backend = false;
    const auto selection = backend_selection(args, explicit_backend);
    auto result = sbp::render_preview(request, selection);
    if (!result.ok()) {
        std::fprintf(stderr, "error: %s (%s)\n", result.error().message.c_str(),
                     result.error().context.c_str());
        return kExitRuntime;
    }

    const auto& stats = result.value().stats;
    if (args.json) {
        json out{{"out", out_path},
                 {"set", set_to_json(material)},
                 {"stats", {{"backend", stats.backend},
                            {"device", stats.device_name},
                            {"cpu_ms", stats.cpu_ms},
                            {"gpu_ms", stats.gpu_ms},
                            {"samples", stats.samples_rendered},
                            {"fell_back", stats.fell_back},
                            {"fallback_reason", stats.fallback_reason},
                            {"warnings", stats.warnings}}}};
        std::printf("%s\n", out.dump(2).c_str());
    } else {
        if (!args.quiet) print_set(material, false);
        std::printf("\nrendered %ux%u @ %u spp in %.1f ms (%s) -> %s\n", settings.width,
                    settings.height, stats.samples_rendered,
                    stats.cpu_ms + stats.gpu_ms, stats.backend.c_str(), out_path.c_str());
        if (stats.fell_back) std::printf("note: %s\n", stats.fallback_reason.c_str());
        for (const auto& warning : stats.warnings) {
            std::fprintf(stderr, "warn: %s\n", warning.c_str());
        }
    }
    return kExitOk;
}

int cmd_batch(const Args& args) {
    auto report = sbp::detect_folder(args.positional.front(), detect_options(args));
    if (!report.ok()) {
        std::fprintf(stderr, "error: %s\n", report.error().message.c_str());
        return kExitRuntime;
    }
    if (report.value().sets.empty()) {
        std::fprintf(stderr, "error: no material sets detected\n");
        return kExitRuntime;
    }
    const std::vector<std::string> detect_warnings = report.value().warnings;
    if (!args.json) {
        for (const auto& warning : detect_warnings) {
            std::fprintf(stderr, "warn: %s\n", warning.c_str());
        }
    }

    sbp::BatchSpec spec;
    const OutputNamePlan plan = output_name_plan(args, "{set_name}_preview{ext}");
    spec.materials = report.value().sets;
    spec.settings = render_settings(args);
    // --beside writes each preview next to its own .pbr.json, so a central
    // output directory is meaningless there and stays empty by design.
    spec.output_beside_material = args.beside;
    spec.output_dir = args.beside ? std::string() : (args.out.empty() ? "renders" : args.out);
    spec.filename_pattern = plan.pattern;
    spec.format = plan.format;
    spec.tag = plan.tag;
    spec.git_sha = plan.git_sha;
    spec.workers = static_cast<std::uint32_t>(std::max(args.workers, 0));
    spec.max_in_flight = static_cast<std::size_t>(std::max(args.max_in_flight, 0));
    spec.skip_existing = !args.no_skip;
    spec.continue_on_error = !args.stop_on_error;

    bool explicit_backend = false;
    spec.backend = backend_selection(args, explicit_backend);

    sbp::ProgressCallback progress;
    if (!args.json && !args.quiet) {
        progress = [](std::size_t done, std::size_t total, const sbp::BatchItemResult& item) {
            std::printf("[%zu/%zu] %s%s\n", done, total, item.set_name.c_str(),
                        item.ok ? (item.skipped ? " (skipped)" : "") : " (failed)");
            std::fflush(stdout);
        };
    }

    auto result = sbp::run_batch(spec, progress);
    if (!result.ok()) {
        std::fprintf(stderr, "error: %s\n", result.error().message.c_str());
        return kExitRuntime;
    }
    const auto& value = result.value();
    if (args.json) {
        json items = json::array();
        for (const auto& item : value.items) {
            items.push_back({{"set", item.set_name},
                             {"out", item.output_path},
                             {"ok", item.ok},
                             {"skipped", item.skipped},
                             {"ms", item.elapsed_ms},
                             {"error", item.error.ok() ? std::string() : item.error.message}});
        }
        json out{{"succeeded", value.succeeded},
                 {"failed", value.failed},
                 {"skipped", value.skipped},
                 {"total_ms", value.total_ms},
                 {"throughput_per_s", value.throughput_per_s},
                 {"peak_rss_bytes", value.peak_rss_bytes},
                 {"peak_vram_bytes", value.peak_vram_bytes},
                 {"warnings", value.warnings},
                 {"detect_warnings", detect_warnings},
                 {"items", items}};
        std::printf("%s\n", out.dump(2).c_str());
    } else {
        std::printf("\n%zu ok, %zu failed, %zu skipped in %.1f ms (%.2f img/s)\n", value.succeeded,
                    value.failed, value.skipped, value.total_ms, value.throughput_per_s);
        std::size_t shown = 0;
        for (const auto& warning : value.warnings) {
            if (shown++ == 10) {
                std::fprintf(stderr, "warn: ... %zu more warning(s); use --json to see them\n",
                             value.warnings.size() - 10);
                break;
            }
            std::fprintf(stderr, "warn: %s\n", warning.c_str());
        }
    }
    return value.failed == 0 ? kExitOk : kExitRuntime;
}

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    // argv is decoded in the ANSI code page, so a CJK folder argument arrives
    // mangled before any code runs. Re-read the wide command line as UTF-8 and
    // hand the parser that instead.
    std::vector<std::string> utf8_args = sbp::command_line_utf8();
    std::vector<char*> utf8_argv;
    if (!utf8_args.empty()) {
        utf8_argv.reserve(utf8_args.size());
        for (std::string& text : utf8_args) utf8_argv.push_back(text.data());
        argc = static_cast<int>(utf8_argv.size());
        argv = utf8_argv.data();
    }
#endif
    Args args;
    if (!parse_args(argc, argv, args)) {
        print_usage();
        return kExitUsage;
    }
    if (args.command.empty()) {
        print_usage();
        return kExitUsage;
    }
    if (args.quiet) sbp::Logger::set_level(sbp::LogLevel::Error);

    if (args.command == "version" || args.command == "--version") {
        const auto info = sbp::version_info();
        if (args.json) {
            std::printf("{\"name\":\"%s\",\"version\":\"%s\",\"git_sha\":\"%s\",\"build_type\":\"%s\"}\n",
                        sbp::kProjectName, info.version.c_str(), info.git_sha.c_str(),
                        info.build_type.c_str());
        } else {
            std::printf("%s %s (%s, %s)\n", sbp::kProjectName, info.version.c_str(),
                        info.git_sha.c_str(), info.build_type.c_str());
        }
        return kExitOk;
    }

    if (args.command == "backends") {
        for (const auto& name : sbp::available_backends()) std::printf("%s\n", name.c_str());
        return kExitOk;
    }

    if (args.command == "presets") return cmd_presets(args);

    if (args.command == "detect" || args.command == "render" || args.command == "batch") {
        if (args.positional.empty()) {
            std::fprintf(stderr, "error: '%s' requires a path argument\n", args.command.c_str());
            return kExitUsage;
        }
        if (args.command == "detect") return cmd_detect(args);
        if (args.command == "render") return cmd_render(args);
        return cmd_batch(args);
    }

    std::fprintf(stderr, "error: unknown command '%s'\n", args.command.c_str());
    print_usage();
    return kExitUsage;
}
