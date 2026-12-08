// SPDX-License-Identifier: MIT
#include "sbp/render/settings_io.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "nlohmann/json.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace sbp {

namespace {

constexpr int kSettingsVersion = 1;

const char* tonemap_name(Tonemap value) {
    switch (value) {
        case Tonemap::Agx: return "agx";
        case Tonemap::Reinhard: return "reinhard";
        case Tonemap::Linear: return "linear";
        case Tonemap::Aces: break;
    }
    return "aces";
}

Tonemap tonemap_from_name(const std::string& name) {
    if (name == "agx") return Tonemap::Agx;
    if (name == "reinhard") return Tonemap::Reinhard;
    if (name == "linear") return Tonemap::Linear;
    return Tonemap::Aces;
}

const char* bg_name(BgMode mode) {
    switch (mode) {
        case BgMode::Transparent: return "transparent";
        case BgMode::Gradient: return "gradient";
        case BgMode::Solid: break;
    }
    return "solid";
}

BgMode bg_from_name(const std::string& name) {
    if (name == "solid") return BgMode::Solid;
    if (name == "gradient") return BgMode::Gradient;
    return BgMode::Transparent;   // unknown / missing -> the RenderSettings default
}

float read_float(const json& parent, const char* key, float fallback) {
    const auto it = parent.find(key);
    return it != parent.end() && it->is_number() ? it->get<float>() : fallback;
}

bool read_bool(const json& parent, const char* key, bool fallback) {
    const auto it = parent.find(key);
    return it != parent.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

std::string read_string(const json& parent, const char* key, const std::string& fallback) {
    const auto it = parent.find(key);
    return it != parent.end() && it->is_string() ? it->get<std::string>() : fallback;
}

void read_rgb(const json& parent, const char* key, float (&out)[3]) {
    const auto it = parent.find(key);
    if (it == parent.end() || !it->is_array() || it->size() != 3) return;
    for (int i = 0; i < 3; ++i) {
        if ((*it)[static_cast<std::size_t>(i)].is_number()) {
            out[i] = (*it)[static_cast<std::size_t>(i)].get<float>();
        }
    }
}

}  // namespace

std::string settings_to_json(const RenderSettings& s) {
    json light;
    light["envmap_path"] = s.lighting.envmap_path;
    light["env_intensity"] = s.lighting.env_intensity;
    light["env_rotation_deg"] = s.lighting.env_rotation_deg;
    light["key_intensity"] = s.lighting.key_intensity;
    light["key_azimuth_deg"] = s.lighting.key_azimuth_deg;
    light["key_elevation_deg"] = s.lighting.key_elevation_deg;
    light["key_size_deg"] = s.lighting.key_size_deg;
    light["key_color"] = {s.lighting.key_color[0], s.lighting.key_color[1],
                          s.lighting.key_color[2]};
    light["fill_intensity"] = s.lighting.fill_intensity;
    light["fill_color"] = {s.lighting.fill_color[0], s.lighting.fill_color[1],
                           s.lighting.fill_color[2]};
    light["rim_intensity"] = s.lighting.rim_intensity;
    light["ambient"] = s.lighting.ambient;
    light["ground_plane"] = s.lighting.ground_plane;

    json camera;
    camera["yaw_deg"] = s.camera.yaw_deg;
    camera["pitch_deg"] = s.camera.pitch_deg;
    camera["distance_scale"] = s.camera.distance_scale;
    camera["fov_y_deg"] = s.camera.fov_y_deg;

    json doc;
    doc["settings_version"] = kSettingsVersion;
    doc["width"] = s.width;
    doc["height"] = s.height;
    doc["spp"] = s.spp;
    doc["tonemap"] = tonemap_name(s.tonemap);
    doc["exposure"] = s.exposure;
    doc["tiling"] = s.tiling;
    doc["normal_strength"] = s.normal_strength;
    doc["height_strength"] = s.height_strength;
    doc["background"] = bg_name(s.background);
    doc["bg_color"] = {s.bg_color[0], s.bg_color[1], s.bg_color[2]};
    doc["lighting"] = light;
    doc["camera"] = camera;
    return doc.dump(2);
}

Result<RenderSettings> settings_from_json(const std::string& text) {
    json doc;
    try {
        doc = json::parse(text);
    } catch (const std::exception& e) {
        return make_error(ErrorCode::ParseError, std::string("invalid settings JSON: ") + e.what(),
                          "settings_from_json");
    }
    if (!doc.is_object()) {
        return make_error(ErrorCode::ParseError, "settings document must be a JSON object",
                          "settings_from_json");
    }
    const auto version = doc.find("settings_version");
    if (version != doc.end() && version->is_number() &&
        version->get<int>() > kSettingsVersion) {
        return make_error(ErrorCode::Unsupported,
                          "settings_version is newer than this build supports",
                          "settings_from_json");
    }

    RenderSettings s;
    const auto width = doc.find("width");
    if (width != doc.end() && width->is_number_integer()) {
        s.width = static_cast<std::uint32_t>(
            std::clamp(width->get<int>(), 16, 8192));
    }
    const auto height = doc.find("height");
    if (height != doc.end() && height->is_number_integer()) {
        s.height = static_cast<std::uint32_t>(
            std::clamp(height->get<int>(), 16, 8192));
    }
    const auto spp = doc.find("spp");
    if (spp != doc.end() && spp->is_number_integer()) {
        s.spp = static_cast<std::uint32_t>(std::clamp(spp->get<int>(), 1, 64));
    }
    s.tonemap = tonemap_from_name(read_string(doc, "tonemap", tonemap_name(s.tonemap)));
    s.background = bg_from_name(read_string(doc, "background", bg_name(s.background)));
    s.exposure = std::clamp(read_float(doc, "exposure", s.exposure), -8.0f, 8.0f);
    s.tiling = std::clamp(read_float(doc, "tiling", s.tiling), 0.05f, 16.0f);
    s.normal_strength =
        std::clamp(read_float(doc, "normal_strength", s.normal_strength), 0.0f, 4.0f);
    s.height_strength =
        std::clamp(read_float(doc, "height_strength", s.height_strength), 0.0f, 4.0f);
    read_rgb(doc, "bg_color", s.bg_color);

    if (const auto light = doc.find("lighting"); light != doc.end() && light->is_object()) {
        s.lighting.envmap_path = read_string(*light, "envmap_path", s.lighting.envmap_path);
        s.lighting.env_intensity =
            std::clamp(read_float(*light, "env_intensity", s.lighting.env_intensity), 0.0f, 8.0f);
        s.lighting.env_rotation_deg =
            read_float(*light, "env_rotation_deg", s.lighting.env_rotation_deg);
        s.lighting.key_intensity =
            std::clamp(read_float(*light, "key_intensity", s.lighting.key_intensity), 0.0f, 10.0f);
        s.lighting.key_azimuth_deg =
            read_float(*light, "key_azimuth_deg", s.lighting.key_azimuth_deg);
        s.lighting.key_elevation_deg =
            std::clamp(read_float(*light, "key_elevation_deg", s.lighting.key_elevation_deg),
                       -90.0f, 90.0f);
        s.lighting.key_size_deg =
            std::clamp(read_float(*light, "key_size_deg", s.lighting.key_size_deg), 0.2f, 30.0f);
        read_rgb(*light, "key_color", s.lighting.key_color);
        s.lighting.fill_intensity =
            std::clamp(read_float(*light, "fill_intensity", s.lighting.fill_intensity), 0.0f, 8.0f);
        read_rgb(*light, "fill_color", s.lighting.fill_color);
        s.lighting.rim_intensity =
            std::clamp(read_float(*light, "rim_intensity", s.lighting.rim_intensity), 0.0f, 8.0f);
        s.lighting.ambient = std::clamp(read_float(*light, "ambient", s.lighting.ambient),
                                        0.0f, 4.0f);
        s.lighting.ground_plane = read_bool(*light, "ground_plane", s.lighting.ground_plane);
    }

    if (const auto camera = doc.find("camera"); camera != doc.end() && camera->is_object()) {
        s.camera.yaw_deg = read_float(*camera, "yaw_deg", s.camera.yaw_deg);
        s.camera.pitch_deg =
            std::clamp(read_float(*camera, "pitch_deg", s.camera.pitch_deg), -89.0f, 89.0f);
        s.camera.distance_scale =
            std::clamp(read_float(*camera, "distance_scale", s.camera.distance_scale), 0.3f, 3.0f);
        s.camera.fov_y_deg =
            std::clamp(read_float(*camera, "fov_y_deg", s.camera.fov_y_deg), 5.0f, 120.0f);
    }
    return s;
}

Result<bool> save_settings_file(const RenderSettings& settings, const std::string& path) {
    const std::string text = settings_to_json(settings);
    const std::string temp = path + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return make_error(ErrorCode::IoError, "cannot open file for writing", path);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out.good()) return make_error(ErrorCode::IoError, "cannot write settings", path);
    }
    std::error_code ec;
    fs::rename(temp, path, ec);
    if (ec) {
        fs::remove(temp, ec);
        return make_error(ErrorCode::IoError, "cannot move settings into place", path);
    }
    return true;
}

Result<RenderSettings> load_settings_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return make_error(ErrorCode::NotFound, "cannot open settings file", path);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    auto parsed = settings_from_json(buffer.str());
    if (!parsed.ok()) {
        return make_error(parsed.error().code, parsed.error().message, path);
    }
    return parsed.value();
}

bool settings_equal(const RenderSettings& a, const RenderSettings& b) {
    if (a.width != b.width || a.height != b.height || a.spp != b.spp ||
        a.tonemap != b.tonemap || a.background != b.background ||
        a.wireframe_overlay != b.wireframe_overlay) {
        return false;
    }
    if (a.exposure != b.exposure || a.tiling != b.tiling ||
        a.normal_strength != b.normal_strength || a.height_strength != b.height_strength) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (a.bg_color[i] != b.bg_color[i]) return false;
    }
    const CameraSettings& ca = a.camera;
    const CameraSettings& cb = b.camera;
    if (ca.yaw_deg != cb.yaw_deg || ca.pitch_deg != cb.pitch_deg ||
        ca.distance_scale != cb.distance_scale || ca.fov_y_deg != cb.fov_y_deg) {
        return false;
    }
    const LightingSettings& la = a.lighting;
    const LightingSettings& lb = b.lighting;
    if (la.envmap_path != lb.envmap_path || la.env_intensity != lb.env_intensity ||
        la.env_rotation_deg != lb.env_rotation_deg || la.key_intensity != lb.key_intensity ||
        la.key_azimuth_deg != lb.key_azimuth_deg ||
        la.key_elevation_deg != lb.key_elevation_deg || la.key_size_deg != lb.key_size_deg ||
        la.fill_intensity != lb.fill_intensity || la.rim_intensity != lb.rim_intensity ||
        la.ambient != lb.ambient || la.ground_plane != lb.ground_plane) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (la.key_color[i] != lb.key_color[i]) return false;
        if (la.fill_color[i] != lb.fill_color[i]) return false;
    }
    return true;
}

}  // namespace sbp
