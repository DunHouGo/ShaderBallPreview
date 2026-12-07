// SPDX-License-Identifier: MIT
#include "sbp/pbr/profile.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <string>

#include "nlohmann/json.hpp"
#include "sbp/core/log.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace sbp {

namespace {

bool role_from_json(const std::string& s, TextureRole& out) {
    const auto role = role_from_string(s);
    if (!role.has_value()) return false;
    out = *role;
    return true;
}

/// Locate the profiles directory: env override -> compile-time source dir -> ./profiles
fs::path profiles_root() {
    if (const char* env = std::getenv("SBP_DATA_DIR"); env != nullptr && *env != '\0') {
        fs::path candidate = fs::path(env) / "profiles";
        if (fs::is_directory(candidate)) return candidate;
    }
#ifdef SBP_PROFILES_DIR
    if (fs::is_directory(SBP_PROFILES_DIR)) return fs::path(SBP_PROFILES_DIR);
#endif
    return fs::path("profiles");
}

Result<NamingProfile> parse_profile(const std::string& text, const std::string& origin) {
    json doc;
    try {
        doc = json::parse(text);
    } catch (const std::exception& e) {
        return make_error(ErrorCode::ParseError, std::string("invalid JSON: ") + e.what(), origin);
    }

    NamingProfile profile;
    try {
        profile.id = doc.value("id", "");
        profile.display_name = doc.value("display_name", profile.id);
        profile.priority = doc.value("priority", 0);
        profile.layout_hint = doc.value("layout_hint", "");
        profile.split_packed_maps = doc.value("split_packed_maps", false);
        profile.profile_bonus = doc.value("profile_bonus", 0.0f);

        if (doc.contains("map_tokens")) {
            profile.map_tokens = doc.at("map_tokens").get<std::vector<std::string>>();
        }
        if (doc.contains("aliases")) {
            profile.aliases = doc.at("aliases").get<std::vector<std::string>>();
        }

        if (!doc.contains("rules") || !doc.at("rules").is_array()) {
            return make_error(ErrorCode::ParseError, "profile has no rules array", origin);
        }
        for (const auto& rule_doc : doc.at("rules")) {
            RoleRule rule;
            rule.id = rule_doc.value("id", "");
            rule.pattern = rule_doc.value("pattern", "");
            // Profiles are authored with PCRE-style "(?i)"; std::regex rejects
            // inline flags, so the flag is stripped and icase is used instead.
            if (rule.pattern.rfind("(?i)", 0) == 0) rule.pattern.erase(0, 4);
            rule.priority = rule_doc.value("priority", 0);
            rule.weight = rule_doc.value("weight", 1.0f);
            rule.anchors_stem = rule_doc.value("anchors_stem", true);
            rule.channel_mask = rule_doc.value("channel_mask", 0xFu);
            rule.packed_channels = rule_doc.value("packed_channels", "");
            rule.note = rule_doc.value("note", "");

            const std::string role_name = rule_doc.value("role", "Unknown");
            if (!role_from_json(role_name, rule.role)) {
                return make_error(ErrorCode::ParseError,
                                  "unknown role '" + role_name + "' in rule " + rule.id, origin);
            }
            const std::string space = rule_doc.value("colorspace", "Linear");
            const auto cs = colorspace_from_string(space);
            if (!cs.has_value()) {
                return make_error(ErrorCode::ParseError,
                                  "unknown colorspace '" + space + "' in rule " + rule.id, origin);
            }
            rule.colorspace = *cs;

            if (rule.id.empty()) {
                return make_error(ErrorCode::ParseError, "rule without id", origin);
            }
            profile.rules.push_back(std::move(rule));
        }
    } catch (const std::exception& e) {
        return make_error(ErrorCode::ParseError, std::string("schema error: ") + e.what(), origin);
    }

    if (profile.id.empty()) {
        return make_error(ErrorCode::ParseError, "profile without id", origin);
    }

    auto validation = profile.validate();
    if (!validation.ok()) return validation.error();

    std::stable_sort(profile.rules.begin(), profile.rules.end(),
                     [](const RoleRule& a, const RoleRule& b) { return a.priority > b.priority; });
    return profile;
}

}  // namespace

Result<bool> NamingProfile::validate() const {
    if (rules.empty()) {
        return make_error(ErrorCode::ParseError, "profile '" + id + "' has no rules", id);
    }
    std::vector<std::string> seen;
    for (const auto& rule : rules) {
        for (const auto& other : seen) {
            if (other == rule.id) {
                return make_error(ErrorCode::ParseError, "duplicate rule id '" + rule.id + "'", id);
            }
        }
        seen.push_back(rule.id);

        if (rule.pattern.empty()) {
            return make_error(ErrorCode::ParseError, "empty pattern in rule '" + rule.id + "'", id);
        }
        if (rule.anchors_stem && rule.pattern.back() != '$') {
            return make_error(ErrorCode::ParseError,
                              "rule '" + rule.id + "' must be anchored with '$'", id);
        }
        try {
            const std::regex probe(rule.pattern, std::regex::ECMAScript | std::regex::icase);
            (void)probe;
        } catch (const std::regex_error& e) {
            return make_error(ErrorCode::ParseError,
                              "rule '" + rule.id + "' has invalid regex: " + e.what(), id);
        }
        if (rule.role == TextureRole::Unknown) {
            return make_error(ErrorCode::ParseError, "rule '" + rule.id + "' has Unknown role", id);
        }
    }
    return true;
}

Result<NamingProfile> load_profile(const std::string& json_path) {
    std::ifstream in(json_path);
    if (!in) {
        return make_error(ErrorCode::NotFound, "cannot open profile", json_path);
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse_profile(text, json_path);
}

Result<std::vector<NamingProfile>> builtin_profiles() {
    const fs::path root = profiles_root();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        return make_error(ErrorCode::NotFound,
                          "profiles directory not found (set SBP_DATA_DIR)", root.string());
    }

    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() == ".json") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());

    if (files.empty()) {
        return make_error(ErrorCode::NotFound, "no profile JSON files found", root.string());
    }

    std::vector<NamingProfile> out;
    out.reserve(files.size());
    for (const auto& file : files) {
        auto profile = load_profile(file.string());
        if (!profile.ok()) {
            SBP_WARN("skipping profile " + file.string() + ": " + profile.error().message);
            continue;
        }
        out.push_back(std::move(profile.value()));
    }
    if (out.empty()) {
        return make_error(ErrorCode::ParseError, "no valid profile loaded", root.string());
    }

    std::stable_sort(out.begin(), out.end(), [](const NamingProfile& a, const NamingProfile& b) {
        return a.priority > b.priority;
    });
    return out;
}

}  // namespace sbp
