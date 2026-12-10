// SPDX-License-Identifier: MIT
#include "sbp/render/preset.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "nlohmann/json.hpp"
#include "sbp/core/paths.hpp"
#include "sbp/render/settings_io.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace sbp {

namespace {

constexpr int kPresetDocVersion = 1;
constexpr std::size_t kMaxNameLength = 64;

bool is_name_separator(unsigned char c) {
    switch (c) {
        case '/':
        case '\\':
        case ':':
        case '*':
        case '?':
        case '"':
        case '<':
        case '>':
        case '|':
            return true;
        default:
            return c < 0x20 || c == 0x7F;
    }
}

bool is_trim_char(unsigned char c) {
    return c == ' ' || c == '\t' || c == '-' || c == '.';
}

/// Truncates without splitting a UTF-8 sequence: continuation bytes are 10xxxxxx.
void truncate_utf8(std::string& text, std::size_t limit) {
    if (text.size() <= limit) return;
    std::size_t cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) --cut;
    text.resize(cut);
}

bool is_reserved_device_name(const std::string& stem) {
    static const char* kReserved[] = {"con",  "prn",  "aux",  "nul",  "com1", "com2", "com3",
                                      "com4", "com5", "com6", "com7", "com8", "com9", "lpt1",
                                      "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8",
                                      "lpt9"};
    std::string lower;
    lower.reserve(stem.size());
    for (char c : stem) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    for (const char* reserved : kReserved) {
        if (lower == reserved) return true;
    }
    return false;
}

std::string file_stem(const std::string& path) {
    return path_utf8(path_from_utf8(path).stem());
}

std::string iso8601_now() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

std::string environment(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

std::string read_text_file(const std::string& path, std::string& error) {
    // The stream takes a narrow path, which the CRT reads in the ANSI code page.
    std::ifstream in(utf8_to_native(path), std::ios::binary);
    if (!in) {
        error = "cannot open preset file";
        return {};
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

bool same_path(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    const fs::path ca = fs::weakly_canonical(path_from_utf8(a), ec);
    const fs::path cb = fs::weakly_canonical(path_from_utf8(b), ec);
    return !ec && ca == cb;
}

std::string read_meta_string(const json& meta, const char* key) {
    const auto it = meta.find(key);
    return it != meta.end() && it->is_string() ? it->get<std::string>() : std::string();
}

}  // namespace

const char* to_string(PresetScope scope) {
    switch (scope) {
        case PresetScope::Bundled: return "bundled";
        case PresetScope::MaterialFolder: return "material";
        case PresetScope::User: break;
    }
    return "user";
}

std::string sanitise_preset_name(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (const char raw : name) {
        const auto c = static_cast<unsigned char>(raw);
        out.push_back(is_name_separator(c) ? '-' : raw);
    }
    // Collapse runs of separators/whitespace introduced by the substitution and
    // trim the ends, so " a / b " does not become "-a---b-".
    std::string collapsed;
    collapsed.reserve(out.size());
    bool last_was_gap = false;
    for (const char c : out) {
        const bool gap = c == ' ' || c == '-';
        if (gap && last_was_gap) continue;
        collapsed.push_back(c);
        last_was_gap = gap;
    }
    out = collapsed;
    std::size_t begin = 0;
    while (begin < out.size() && is_trim_char(static_cast<unsigned char>(out[begin]))) ++begin;
    std::size_t end = out.size();
    while (end > begin && is_trim_char(static_cast<unsigned char>(out[end - 1]))) --end;
    out = out.substr(begin, end - begin);
    truncate_utf8(out, kMaxNameLength);
    // A trailing dot or space is invalid on Windows; the trim pass removed dots,
    // but truncation can reintroduce one.
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    if (out.empty()) return "preset";
    if (is_reserved_device_name(out)) out += "_preset";
    return out;
}

std::string user_presets_dir() {
#if defined(_WIN32)
    // getenv() yields the ANSI spelling, which is exactly what fs::path's narrow
    // constructor decodes; only the returned label is UTF-8.
    const std::string appdata = environment("APPDATA");
    const fs::path base = appdata.empty() ? fs::temp_directory_path() : fs::path(appdata);
    return path_utf8(base / "ShaderBallPreview" / "presets");
#elif defined(__APPLE__)
    const std::string home = environment("HOME");
    const fs::path base = home.empty() ? fs::temp_directory_path() : fs::path(home);
    return path_utf8(base / "Library" / "Application Support" / "ShaderBallPreview" / "presets");
#else
    std::string xdg = environment("XDG_CONFIG_HOME");
    fs::path base;
    if (!xdg.empty()) {
        base = xdg;
    } else {
        const std::string home = environment("HOME");
        base = home.empty() ? fs::temp_directory_path() : fs::path(home) / ".config";
    }
    return path_utf8(base / "ShaderBallPreview" / "presets");
#endif
}

std::vector<PresetRoot> preset_roots(const std::string& executable_dir,
                                     const std::vector<std::string>& material_dirs) {
    std::vector<PresetRoot> roots;
    auto add = [&roots](const fs::path& directory, PresetScope scope) {
        if (directory.empty()) return;
        const std::string text = path_utf8(directory);
        for (const PresetRoot& existing : roots) {
            if (same_path(existing.directory, text)) return;
        }
        roots.push_back({text, scope});
    };

    if (!executable_dir.empty()) {
        const fs::path exe = path_from_utf8(executable_dir);
        add(exe / "Presets", PresetScope::Bundled);
        add(exe / ".." / "Resources" / "Presets", PresetScope::Bundled);
    }
    // Development convenience: running from a checkout finds ./presets without
    // any flag. Packaged builds have no such directory and skip it.
    std::error_code ec;
    const fs::path cwd_presets = fs::current_path(ec) / "presets";
    if (!ec && fs::is_directory(cwd_presets, ec)) add(cwd_presets, PresetScope::Bundled);

    add(user_presets_dir(), PresetScope::User);

    for (const std::string& material_dir : material_dirs) {
        if (material_dir.empty()) continue;
        const fs::path folder = path_from_utf8(material_dir);
        add(folder, PresetScope::MaterialFolder);
        add(folder / "presets", PresetScope::MaterialFolder);
    }
    return roots;
}

namespace {

/// Material folders also contain `.pbr.json` sidecars; only the documented preset
/// names are considered there.
bool accept_preset_filename(const fs::path& path, PresetScope scope) {
    if (path.extension() != ".json") return false;
    if (scope != PresetScope::MaterialFolder) return true;
    const std::string filename = path_utf8(path.filename());
    if (filename == "preset.json") return true;
    static const std::string kSuffix = ".preset.json";
    return filename.size() > kSuffix.size() &&
           filename.compare(filename.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0;
}

}  // namespace

std::vector<PresetInfo> list_presets(const std::vector<PresetRoot>& roots) {
    std::vector<PresetInfo> out;
    std::map<std::string, std::size_t> by_name;

    for (const PresetRoot& root : roots) {
        std::error_code ec;
        const fs::path root_dir = path_from_utf8(root.directory);
        if (!fs::is_directory(root_dir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(root_dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            if (!accept_preset_filename(entry.path(), root.scope)) continue;

            PresetInfo info;
            info.path = path_utf8(entry.path());
            info.id = path_utf8(entry.path().stem());
            info.name = info.id;
            info.scope = root.scope;

            std::string read_error;
            const std::string text = read_text_file(info.path, read_error);
            if (!read_error.empty()) {
                info.error = read_error;
            } else {
                auto parsed = preset_from_json(text, info.id);
                if (parsed.ok()) {
                    const PresetDocument& doc = parsed.value();
                    info.name = doc.name.empty() ? info.id : doc.name;
                    info.description = doc.description;
                    info.author = doc.author;
                    info.created = doc.created;
                    info.legacy = doc.legacy;
                } else {
                    info.error = parsed.error().message;
                }
            }

            const auto found = by_name.find(info.name);
            if (found != by_name.end()) {
                // Same name in a more specific scope replaces the generic one.
                if (out[found->second].scope <= info.scope) out[found->second] = std::move(info);
                continue;
            }
            by_name.emplace(info.name, out.size());
            out.push_back(std::move(info));
        }
    }

    std::sort(out.begin(), out.end(), [](const PresetInfo& a, const PresetInfo& b) {
        const std::string left = a.name;
        const std::string right = b.name;
        const int cmp = left.compare(right);
        return cmp != 0 ? cmp < 0 : a.path < b.path;
    });
    return out;
}

Result<std::string> resolve_preset(const std::string& reference,
                                   const std::vector<PresetRoot>& roots) {
    if (reference.empty()) {
        return make_error(ErrorCode::InvalidArgument, "preset name is empty", "resolve_preset");
    }
    std::error_code ec;
    const fs::path reference_path = path_from_utf8(reference);
    const bool looks_like_path =
        reference.find('/') != std::string::npos || reference.find('\\') != std::string::npos ||
        reference_path.extension() == ".json";
    if (looks_like_path) {
        if (!fs::is_regular_file(reference_path, ec)) {
            return make_error(ErrorCode::NotFound, "preset file not found", reference);
        }
        return path_utf8(fs::weakly_canonical(reference_path, ec));
    }
    // Most specific scope first so a folder preset shadows a user preset.
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
        const fs::path candidate = path_from_utf8(it->directory) / path_from_utf8(reference + ".json");
        if (fs::is_regular_file(candidate, ec)) {
            return path_utf8(fs::weakly_canonical(candidate, ec));
        }
        if (ec) ec.clear();
    }
    // The display name inside the document can differ from the file stem
    // ("Soft studio" living in preset.json), which is the name users see.
    auto lower = [](const std::string& text) {
        std::string out = text;
        for (char& c : out) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return out;
    };
    const std::string wanted = lower(reference);
    for (const PresetInfo& info : list_presets(roots)) {
        if (!info.error.empty()) continue;
        if (info.name == reference || lower(info.name) == wanted) return info.path;
    }
    return make_error(ErrorCode::NotFound,
                      "no preset named '" + reference + "' in the preset directories",
                      reference);
}

std::string preset_to_json(const PresetDocument& preset) {
    json meta;
    meta["name"] = preset.name;
    if (!preset.description.empty()) meta["description"] = preset.description;
    if (!preset.author.empty()) meta["author"] = preset.author;
    if (!preset.created.empty()) meta["created"] = preset.created;
    meta["generator"] = "ShaderBallPreview preset";

    json doc;
    doc["preset_version"] = kPresetDocVersion;
    doc["preset"] = meta;
    doc["settings"] = json::parse(settings_to_json(preset.settings));
    return doc.dump(2);
}

Result<PresetDocument> preset_from_json(const std::string& text, const std::string& fallback_name) {
    json doc;
    try {
        doc = json::parse(text);
    } catch (const std::exception& e) {
        return make_error(ErrorCode::ParseError,
                          std::string("invalid preset JSON: ") + e.what(), "preset_from_json");
    }
    if (!doc.is_object()) {
        return make_error(ErrorCode::ParseError, "preset document must be a JSON object",
                          "preset_from_json");
    }

    const auto version = doc.find("preset_version");
    if (version != doc.end() && version->is_number() && version->get<int>() > kPresetDocVersion) {
        return make_error(ErrorCode::Unsupported,
                          "preset_version is newer than this build supports", "preset_from_json");
    }

    const auto settings_it = doc.find("settings");
    const bool wrapped = doc.contains("preset") && settings_it != doc.end() &&
                         settings_it->is_object();

    PresetDocument preset;
    preset.name = fallback_name;
    preset.legacy = !wrapped;

    std::string settings_text;
    if (wrapped) {
        const json& meta = doc["preset"];
        if (meta.is_object()) {
            const std::string name = read_meta_string(meta, "name");
            if (!name.empty()) preset.name = name;
            preset.description = read_meta_string(meta, "description");
            preset.author = read_meta_string(meta, "author");
            preset.created = read_meta_string(meta, "created");
        }
        settings_text = settings_it->dump();
    } else {
        // Legacy: the whole document is a settings snapshot.
        settings_text = text;
    }

    auto settings = settings_from_json(settings_text);
    if (!settings.ok()) {
        return make_error(settings.error().code, settings.error().message, "preset_from_json");
    }
    preset.settings = settings.value();
    return preset;
}

Result<PresetDocument> load_preset_file(const std::string& path) {
    std::string read_error;
    const std::string text = read_text_file(path, read_error);
    if (!read_error.empty()) {
        return make_error(ErrorCode::NotFound, read_error, path);
    }
    auto parsed = preset_from_json(text, file_stem(path));
    if (!parsed.ok()) return make_error(parsed.error().code, parsed.error().message, path);
    return parsed;
}

Result<bool> save_preset_file(const PresetDocument& preset, const std::string& path) {
    if (path.empty()) {
        return make_error(ErrorCode::InvalidArgument, "preset path is empty", "save_preset_file");
    }
    PresetDocument document = preset;
    if (document.name.empty()) document.name = file_stem(path);
    if (document.name.empty()) document.name = "preset";
    if (document.created.empty()) document.created = iso8601_now();
    if (document.author.empty()) {
        std::string user = environment("USER");
        if (user.empty()) user = environment("USERNAME");
        document.author = user;
    }

    std::error_code ec;
    const fs::path target = path_from_utf8(path);
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    if (ec) {
        return make_error(ErrorCode::IoError, "cannot create preset directory: " + ec.message(),
                          path);
    }

    const std::string text = preset_to_json(document);
    const fs::path temp = path_from_utf8(path + ".tmp");
    {
        std::ofstream out(path_native(temp), std::ios::binary | std::ios::trunc);
        if (!out) return make_error(ErrorCode::IoError, "cannot open file for writing", path);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out.good()) return make_error(ErrorCode::IoError, "cannot write preset", path);
    }
    fs::rename(temp, target, ec);
    if (ec) {
        fs::remove(temp, ec);
        return make_error(ErrorCode::IoError, "cannot move preset into place", path);
    }
    return true;
}

Result<std::string> import_preset_file(const std::string& source, const std::string& directory) {
    auto loaded = load_preset_file(source);
    if (!loaded.ok()) {
        return make_error(loaded.error().code, loaded.error().message, source);
    }
    PresetDocument& document = loaded.value();
    if (document.name.empty()) document.name = file_stem(source);
    const std::string stem = sanitise_preset_name(document.name);
    document.name = stem;

    const fs::path destination = path_from_utf8(directory) / path_from_utf8(stem + ".json");
    if (same_path(source, path_utf8(destination))) return path_utf8(destination);

    auto saved = save_preset_file(document, path_utf8(destination));
    if (!saved.ok()) {
        return make_error(saved.error().code, saved.error().message, path_utf8(destination));
    }
    return path_utf8(destination);
}

}  // namespace sbp
