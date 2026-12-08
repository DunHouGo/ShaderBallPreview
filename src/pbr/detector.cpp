// SPDX-License-Identifier: MIT
#include "sbp/pbr/detector.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_map>

#include "sbp/core/log.hpp"
#include "sbp/pbr/serializer.hpp"

namespace fs = std::filesystem;

namespace sbp {

namespace {

// --------------------------------------------------------------------------- string helpers

std::string lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string strip_separators(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u)) out.push_back(static_cast<char>(std::tolower(u)));
    }
    return out;
}

/// Length of the run of trailing digits in `s` (0 when the last char is not a digit).
std::size_t trailing_digit_run(const std::string& s) {
    std::size_t run = 0;
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (!std::isdigit(static_cast<unsigned char>(*it))) break;
        ++run;
    }
    return run;
}

/// Split a filename stem on [-_. ] and on lower->upper camel boundaries.
///
/// `4K` / `2k` must stay a single token: the camel splitter would otherwise cut
/// `_4K` into `4` + `K`, the resolution-token check would never fire, and the
/// map-tag alias lookup (which runs on the token tail) would miss. That single
/// detail used to fragment every `_4K`-named set into one set per file.
std::vector<std::string> split_tokens(const std::string& stem) {
    std::vector<std::string> tokens;
    std::string current;
    auto flush = [&]() {
        if (!current.empty()) {
            tokens.push_back(current);
            current.clear();
        }
    };
    for (std::size_t i = 0; i < stem.size(); ++i) {
        const char c = stem[i];
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '_' || c == '-' || c == '.' || c == ' ' || c == '(' || c == ')') {
            flush();
            continue;
        }
        if (std::isupper(u) && !current.empty()) {
            const unsigned char prev = static_cast<unsigned char>(current.back());
            const std::size_t digits = trailing_digit_run(current);
            const bool resolution_suffix = digits >= 1 && digits <= 2 && (c == 'K');
            if (!resolution_suffix && (std::islower(prev) || std::isdigit(prev))) flush();
        }
        current.push_back(c);
    }
    flush();
    return tokens;
}

/// Pixel size encoded by a resolution token (`2k`, `2048`, `4K`, `1024px`), or 0
/// when the token is not one. The numeric value is what orders resolution
/// variants, so `16k` correctly ranks above `8k` (string ordering would not).
int resolution_of_token(const std::string& token_lower) {
    static const std::unordered_map<std::string, int> kRes{
        {"512", 512},     {"1k", 1024},   {"1024", 1024}, {"1024px", 1024},
        {"2k", 2048},     {"2048", 2048}, {"2048px", 2048},
        {"4k", 4096},     {"4096", 4096}, {"4096px", 4096},
        {"8k", 8192},     {"8192", 8192},
        {"16k", 16384},
    };
    const auto it = kRes.find(token_lower);
    return it == kRes.end() ? 0 : it->second;
}

bool is_resolution_token(const std::string& token_lower) {
    return resolution_of_token(token_lower) != 0;
}

std::string join_tokens(const std::vector<std::string>& tokens, std::size_t begin) {
    std::string out;
    for (std::size_t i = begin; i < tokens.size(); ++i) out += strip_separators(tokens[i]);
    return out;
}

std::string display_stem(const std::vector<std::string>& tokens, std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count && i < tokens.size(); ++i) {
        if (!out.empty()) out.push_back('_');
        out += tokens[i];
    }
    return out;
}

// --------------------------------------------------------------------------- alias table

struct AliasEntry {
    TextureRole role = TextureRole::Unknown;
    bool packed = false;
    const char* packed_channels = nullptr;
    bool fab_only = false;   // single-letter codes only valid in T_<asset>_<code>_<res> layouts
    float specificity = 1.0f;
};

const std::unordered_map<std::string, AliasEntry>& alias_table() {
    static const std::unordered_map<std::string, AliasEntry> table = [] {
        std::unordered_map<std::string, AliasEntry> m;
        auto add = [&](TextureRole role, std::initializer_list<const char*> names,
                       float specificity = 1.0f) {
            for (const char* name : names) m.emplace(name, AliasEntry{role, false, nullptr, false, specificity});
        };
        auto add_fab = [&](TextureRole role, std::initializer_list<const char*> names) {
            for (const char* name : names) m.emplace(name, AliasEntry{role, false, nullptr, true, 0.6f});
        };

        add(TextureRole::BaseColor,
            {"basecolor", "basecolour", "base_color", "albedo", "diffuse", "diff", "color",
             "colour", "col", "base"});
        add(TextureRole::Metallic, {"metallic", "metalness", "metal", "mtl"});
        add(TextureRole::Roughness, {"roughness", "rough", "rgh"});
        add(TextureRole::Normal,
            {"normal", "norm", "nrm", "nor", "norgl", "normalgl", "nrmgl", "nordx", "normaldx",
             "nrmdx"});
        add(TextureRole::Height, {"height", "displacement", "disp", "bump", "hgt"});
        add(TextureRole::AmbientOcclusion,
            {"ao", "ambientocclusion", "occlusion", "occ", "cavity"});
        add(TextureRole::Emissive, {"emissive", "emission", "emit"});
        add(TextureRole::Opacity, {"opacity", "alpha", "mask", "masks", "cutout"});
        add(TextureRole::Specular, {"specular", "spec", "refl", "reflection"});
        add(TextureRole::Glossiness, {"glossiness", "gloss", "gls"});
        add(TextureRole::Clearcoat, {"clearcoat", "coat"});
        add(TextureRole::ClearcoatRoughness, {"clearcoatroughness", "coatroughness"});
        add(TextureRole::Sheen, {"sheen"});
        add(TextureRole::Anisotropy, {"anisotropy", "aniso"});
        add(TextureRole::Transmission, {"transmission", "translucency", "translucent"});
        add(TextureRole::Ior, {"ior", "indexofrefraction"});
        add(TextureRole::Subsurface, {"subsurface", "sss"});

        // Single-letter UE codes: only trusted when the T_ layout is present.
        add_fab(TextureRole::BaseColor, {"bc", "d"});
        add_fab(TextureRole::Normal, {"n"});
        add_fab(TextureRole::Roughness, {"r"});
        add_fab(TextureRole::Metallic, {"m"});
        add_fab(TextureRole::Height, {"h"});
        add_fab(TextureRole::Emissive, {"e"});
        add_fab(TextureRole::AmbientOcclusion, {"o"});

        m.emplace("arm", AliasEntry{TextureRole::Roughness, true,
                                    "R=AmbientOcclusion,G=Roughness,B=Metallic", false, 0.95f});
        m.emplace("orm", AliasEntry{TextureRole::Roughness, true,
                                    "R=AmbientOcclusion,G=Roughness,B=Metallic", false, 0.95f});
        m.emplace("rma", AliasEntry{TextureRole::Roughness, true,
                                    "R=Roughness,G=Metallic,B=AmbientOcclusion", false, 0.95f});
        m.emplace("mrao", AliasEntry{TextureRole::Roughness, true,
                                     "R=Metallic,G=Roughness,B=AmbientOcclusion", false, 0.9f});
        return m;
    }();
    return table;
}

ColorSpace default_colorspace(TextureRole role) {
    switch (role) {
        case TextureRole::BaseColor:
        case TextureRole::Emissive:
        case TextureRole::Subsurface:
            return ColorSpace::Srgb;
        case TextureRole::Normal:
        case TextureRole::Height:
        case TextureRole::Ior:
            return ColorSpace::Raw;
        default:
            return ColorSpace::Linear;
    }
}

struct ChannelRole {
    std::uint32_t mask;
    TextureRole role;
};

std::vector<ChannelRole> parse_packed(const std::string& spec) {
    std::vector<ChannelRole> out;
    std::stringstream ss(spec);
    std::string item;
    while (std::getline(ss, item, ',')) {
        const auto eq = item.find('=');
        if (eq == std::string::npos) continue;
        const std::string channel = item.substr(0, eq);
        const std::string role_name = item.substr(eq + 1);
        std::uint32_t mask = 0;
        if (channel == "R") mask = 0x1;
        else if (channel == "G") mask = 0x2;
        else if (channel == "B") mask = 0x4;
        else if (channel == "A") mask = 0x8;
        else continue;
        const auto role = role_from_string(role_name);
        if (!role.has_value()) continue;
        out.push_back(ChannelRole{mask, *role});
    }
    return out;
}

// --------------------------------------------------------------------------- file scanning

bool has_image_magic(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    unsigned char header[12] = {0};
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    const auto n = in.gcount();
    if (n < 4) return false;

    const bool png = header[0] == 0x89 && header[1] == 'P' && header[2] == 'N' && header[3] == 'G';
    const bool jpg = header[0] == 0xFF && header[1] == 0xD8;
    const bool exr = header[0] == 0x76 && header[1] == 0x2F && header[2] == 0x31 && header[3] == 0x01;
    const bool bmp = header[0] == 'B' && header[1] == 'M';
    const bool hdr = header[0] == '#' && header[1] == '?';
    return png || jpg || exr || bmp || hdr;
}

struct ScannedFile {
    fs::path path;
    std::string filename;
    std::string stem;
    std::string relative;
    std::vector<std::string> tokens;   // resolution tokens already stripped
    std::string residual_key;
    std::string residual_display;
    TextureRole role = TextureRole::Unknown;
    float confidence = 0.0f;
    float specificity = 1.0f;
    std::string rule_id;
    std::string evidence;
    ColorSpace colorspace = ColorSpace::Linear;
    float profile_bonus = 0.0f;
    bool had_resolution = false;
    int resolution = 0;                // pixels, from any `_1k` / `_2048` style token
    std::vector<ChannelRole> packed;
};

struct GroupKey {
    std::string dir;
    std::string residual;

    bool operator<(const GroupKey& other) const {
        if (dir != other.dir) return dir < other.dir;
        return residual < other.residual;
    }
};

struct Group {
    GroupKey key;
    std::string display_name;
    std::string source_dir;
    std::vector<ScannedFile> files;
    std::string profile_id;
};

/// L1: tail-token alias match. Returns true when a role was found.
bool match_alias(ScannedFile& file, const std::string& profile_id) {
    const auto& table = alias_table();
    const std::size_t n = file.tokens.size();
    const bool fab_layout = lower_copy(file.filename).rfind("t_", 0) == 0;

    for (std::size_t span = std::min<std::size_t>(3, n); span >= 1; --span) {
        if (span > n) continue;
        const std::string candidate = join_tokens(file.tokens, n - span);
        const auto it = table.find(candidate);
        if (it == table.end()) continue;

        const AliasEntry& entry = it->second;
        if (entry.fab_only && !fab_layout) continue;

        file.role = entry.role;
        file.packed = entry.packed ? parse_packed(entry.packed_channels) : std::vector<ChannelRole>{};
        file.specificity = entry.specificity;
        file.confidence = entry.specificity;
        file.rule_id = "alias:" + candidate;
        file.evidence = "token:" + candidate;
        file.colorspace = default_colorspace(entry.role);
        if (profile_id == "fab" && fab_layout) file.profile_bonus = 0.08f;
        else if (profile_id == "polyhaven") file.profile_bonus = 0.05f;

        // Everything from the matched span onward is the map tag; keep the rest.
        file.tokens.resize(n - span);
        return true;
    }
    return false;
}

/// The regex only proves "this stem contains a map tag"; it does not say which
/// tokens form the tag. Drop the shortest trailing token run that appears inside
/// the regex match, so `T_Rock_Moss_BC_4K` keeps `T_Rock_Moss` as its residual
/// instead of its whole stem. Without this, every file of a regex-matched set got
/// a distinct residual and the set splintered into one pseudo-set per texture.
void trim_matched_tag(ScannedFile& file, const std::string& match_text) {
    const std::string match_key = strip_separators(match_text);
    const std::size_t n = file.tokens.size();
    for (std::size_t span = std::min<std::size_t>(3, n); span >= 1; --span) {
        const std::string candidate = join_tokens(file.tokens, n - span);
        if (candidate.size() < 2) continue;
        if (match_key.find(candidate) == std::string::npos) continue;
        file.tokens.resize(n - span);
        return;
    }
}

/// L2: profile regex fallback.
bool match_regex(ScannedFile& file, const std::vector<NamingProfile>& profiles) {
    for (const auto& profile : profiles) {
        for (const auto& rule : profile.rules) {
            std::regex re;
            try {
                re = std::regex(rule.pattern, std::regex::ECMAScript | std::regex::icase);
            } catch (const std::regex_error&) {
                continue;
            }
            std::smatch found;
            if (!std::regex_search(file.stem, found, re)) continue;

            file.role = rule.role;
            file.packed = rule.packed_channels.empty() ? std::vector<ChannelRole>{}
                                                       : parse_packed(rule.packed_channels);
            file.specificity = 0.85f;
            file.confidence = rule.weight * 0.85f;
            file.colorspace = rule.colorspace;
            file.rule_id = rule.id;
            file.evidence = "regex:" + rule.id;
            file.profile_bonus = profile.profile_bonus;
            trim_matched_tag(file, found.str());
            return true;
        }
    }
    return false;
}

/// Removes the trailing map tag from the token list, yielding the residual stem.
void finalize_residual(ScannedFile& file) {
    if (file.tokens.empty()) {
        file.residual_key = strip_separators(fs::path(file.filename).stem().string());
        file.residual_display = fs::path(file.filename).stem().string();
        return;
    }
    // The residual keeps the original casing of the surviving tokens.
    file.residual_display = display_stem(file.tokens, file.tokens.size());
    file.residual_key = strip_separators(file.residual_display);
}

/// Drops trailing resolution tokens before role matching: the alias table is
/// keyed on the token tail, so `diff_1k` only matches once `1k` is gone. The
/// decoded pixel size is kept on the file for resolution-variant ordering.
void strip_resolution_tokens(ScannedFile& file) {
    while (!file.tokens.empty()) {
        const int pixels = resolution_of_token(lower_copy(file.tokens.back()));
        if (pixels == 0) break;
        file.tokens.pop_back();
        file.had_resolution = true;
        file.resolution = std::max(file.resolution, pixels);
    }
}

/// The same tokens can also sit in the middle (`brick_2k_basecolor`). Removing
/// them after matching keeps the residual -- and therefore the set grouping --
/// independent of the resolution, so one material shipped at 1k/2k/4k parses as
/// a single set with resolution variants instead of one set per resolution.
void strip_inner_resolution_tokens(ScannedFile& file) {
    std::vector<std::string> kept;
    kept.reserve(file.tokens.size());
    for (auto& token : file.tokens) {
        const int pixels = resolution_of_token(lower_copy(token));
        if (pixels == 0) {
            kept.push_back(std::move(token));
            continue;
        }
        file.had_resolution = true;
        file.resolution = std::max(file.resolution, pixels);
    }
    file.tokens = std::move(kept);
}

bool is_ignored_name(const std::string& lower_name) {
    static const std::array<const char*, 9> kIgnore{
        "preview", "thumbnail", "thumb", "screenshot", "render", "wireframe",
        "uv",      "checker",   "icon"};
    for (const char* needle : kIgnore) {
        if (lower_name.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::vector<fs::path> scan_files(const fs::path& root, const DetectOptions& options,
                                 std::vector<std::string>& warnings, std::size_t& scanned,
                                 std::vector<std::string>& depth_truncated) {
    std::vector<fs::path> files;
    std::error_code ec;
    const int max_depth = options.max_depth;

    std::function<void(const fs::path&, int)> walk = [&](const fs::path& dir, int depth) {
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (ec) return;
            const fs::path& p = entry.path();
            const std::string name = p.filename().string();
            if (name.empty()) continue;
            if (options.ignore_hidden && name.front() == '.') continue;
            if (entry.is_directory()) {
                if (depth + 1 <= max_depth) walk(p, depth + 1);
                else depth_truncated.push_back(p.string());
                continue;
            }
            if (!entry.is_regular_file()) continue;

            std::string ext = lower_copy(p.extension().string());
            if (ext.empty()) continue;
            const bool allowed =
                std::find(options.extensions.begin(), options.extensions.end(), ext) !=
                options.extensions.end();
            if (!allowed) continue;
            if (is_ignored_name(lower_copy(name))) continue;

            ++scanned;
            if (!has_image_magic(p)) {
                warnings.push_back("not-an-image: " + p.string());
                continue;
            }
            files.push_back(fs::absolute(p));
        }
    };
    walk(root, 0);
    return files;
}

float coverage_of(const MaterialSet& set) {
    const auto required = required_roles(set.model);
    if (required.empty()) return 1.0f;
    std::size_t present = 0;
    for (const auto role : required) {
        if (set.find(role) != nullptr) ++present;
    }
    return static_cast<float>(present) / static_cast<float>(required.size());
}

MaterialSet build_set(Group& group, const DetectOptions& options) {
    MaterialSet set;
    set.name = group.display_name.empty() ? fs::path(group.source_dir).filename().string()
                                          : group.display_name;
    set.source_dir = group.source_dir;
    set.profile_id = group.profile_id;

    if (options.max_files_per_set > 0 && group.files.size() > options.max_files_per_set) {
        set.warnings.push_back("set-too-many-files: " +
                               std::to_string(group.files.size()) + " (soft limit " +
                               std::to_string(options.max_files_per_set) + ")");
    }

    auto relativize = [&](const std::string& absolute_path) {
        std::error_code rel_ec;
        const auto rel = fs::relative(absolute_path, set.source_dir, rel_ec);
        if (rel_ec || rel.empty()) return fs::path(absolute_path).filename().string();
        return rel.string();
    };

    // Expand packed maps into per-channel bindings.
    for (const auto& file : group.files) {
        if (file.role == TextureRole::Unknown) continue;
        if (!file.packed.empty()) {
            for (const auto& channel : file.packed) {
                MapBinding binding;
                binding.role = channel.role;
                binding.path = file.path.string();
                binding.relative_path = relativize(binding.path);
                binding.colorspace = default_colorspace(channel.role);
                binding.confidence = file.confidence;
                binding.matched_rule = file.rule_id;
                binding.evidence = file.evidence + "#" + std::to_string(channel.mask);
                binding.channel_mask = channel.mask;
                binding.resolution = file.resolution;
                set.maps.push_back(std::move(binding));
            }
            continue;
        }
        MapBinding binding;
        binding.role = file.role;
        binding.path = file.path.string();
        binding.relative_path = relativize(binding.path);
        binding.colorspace = file.colorspace;
        binding.confidence = std::min(1.0f, file.confidence + file.profile_bonus);
        binding.matched_rule = file.rule_id;
        binding.evidence = file.evidence;
        binding.resolution = file.resolution;
        set.maps.push_back(std::move(binding));
    }

    // Conflicts: keep every binding, ordered so the primary comes first.
    // Resolution variants (the same material shipped at 1k/2k/4k) are ordered
    // largest-first, so `find(role)` -- and therefore every backend -- always
    // gets the highest resolution available. relative_path breaks the remaining
    // ties so the choice never depends on directory scan order.
    std::stable_sort(set.maps.begin(), set.maps.end(), [](const MapBinding& a, const MapBinding& b) {
        if (a.role != b.role) return static_cast<int>(a.role) < static_cast<int>(b.role);
        if (a.resolution != b.resolution) return a.resolution > b.resolution;
        const bool a_packed = a.channel_mask != 0xF;
        const bool b_packed = b.channel_mask != 0xF;
        if (a_packed != b_packed) return !a_packed;   // dedicated map beats packed map
        if (a.confidence != b.confidence) return a.confidence > b.confidence;
        return a.relative_path < b.relative_path;
    });

    std::set<std::string> seen_roles;
    for (const auto& binding : set.maps) {
        const std::string key = std::string(to_string(binding.role)) + "|" +
                                binding.relative_path + "|" + std::to_string(binding.channel_mask);
        if (!seen_roles.insert(key).second) {
            set.warnings.push_back("duplicate-binding: " + binding.relative_path);
        }
    }

    // Report which resolution won when a role has more than one variant, so a
    // 1k/2k/4k drop is visible instead of silently resolving to whatever the
    // directory scan happened to see first.
    {
        std::vector<std::string> reported;
        for (std::size_t i = 0; i < set.maps.size();) {
            std::size_t j = i;
            while (j < set.maps.size() && set.maps[j].role == set.maps[i].role) ++j;
            const auto& primary = set.maps[i];
            bool distinct = false;
            for (std::size_t k = i + 1; k < j; ++k) {
                if (set.maps[k].relative_path != primary.relative_path) distinct = true;
            }
            if (distinct) {
                std::string line = "resolution-variant: " + std::string(to_string(primary.role)) +
                                   " uses " + primary.relative_path;
                if (primary.resolution > 0) {
                    line += " (" + std::to_string(primary.resolution) + "px)";
                }
                line += "; alternates:";
                for (std::size_t k = i + 1; k < j; ++k) {
                    if (set.maps[k].relative_path == primary.relative_path) continue;
                    line += " " + set.maps[k].relative_path;
                    if (set.maps[k].resolution > 0) {
                        line += " (" + std::to_string(set.maps[k].resolution) + "px)";
                    }
                }
                reported.push_back(std::move(line));
            }
            i = j;
        }
        for (auto& line : reported) set.warnings.push_back(std::move(line));
    }

    // Unmatched files are reported rather than silently dropped.
    for (const auto& file : group.files) {
        if (file.role == TextureRole::Unknown) {
            set.warnings.push_back("unmatched-file: " + file.relative);
        }
    }

    const bool has_gloss = set.find(TextureRole::Glossiness) != nullptr;
    const bool has_spec = set.find(TextureRole::Specular) != nullptr;
    const bool has_metal = set.find(TextureRole::Metallic) != nullptr;
    if (has_gloss && has_spec && !has_metal) set.model = MaterialModel::SpecularGlossiness;
    if (set.find(TextureRole::Clearcoat) != nullptr || set.find(TextureRole::Sheen) != nullptr ||
        set.find(TextureRole::Transmission) != nullptr) {
        set.model = MaterialModel::OpenPbr;
    }

    // Set confidence = weighted mean x coverage factor.
    double weighted = 0.0;
    double weights = 0.0;
    for (const auto& binding : set.maps) {
        if (binding.channel_mask != 0xF) continue;  // count each packed texture once
        weighted += binding.confidence;
        weights += 1.0;
    }
    const float mean = weights > 0.0 ? static_cast<float>(weighted / weights) : 0.0f;
    set.confidence = mean * (0.6f + 0.4f * coverage_of(set));

    if (set.find(TextureRole::BaseColor) == nullptr) {
        set.warnings.push_back("missing-basecolor");
    }
    if (set.find(TextureRole::Normal) == nullptr) {
        set.warnings.push_back("missing-normal");
    }
    if (set.confidence < options.auto_accept_confidence) {
        set.warnings.push_back("low-confidence-set");
    }
    return set;
}

std::string make_set_id(const std::string& source_dir, const std::string& name) {
    const std::string seed = source_dir + "|" + name;
    std::uint64_t hash = 1469598103934665603ull;
    for (char c : seed) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ull;
    }
    char buffer[24] = {0};
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

std::string detect_profile_id(const std::vector<ScannedFile>& files) {
    bool t_prefix = false;
    bool dotted = false;
    bool dashed = false;
    bool pascal = false;
    bool resolution = false;
    for (const auto& file : files) {
        const std::string lower = lower_copy(file.filename);
        if (lower.rfind("t_", 0) == 0) t_prefix = true;
        if (file.filename.find('.') != std::string::npos) dotted = true;
        if (file.filename.find('-') != std::string::npos) dashed = true;
        if (file.had_resolution) resolution = true;
        for (std::size_t i = 1; i < file.filename.size(); ++i) {
            if (std::isupper(static_cast<unsigned char>(file.filename[i]))) {
                pascal = true;
                break;
            }
        }
    }
    if (t_prefix) return "fab";
    if (resolution) return "polyhaven";
    if (dashed) return "polygon";
    if (pascal) return "gsg";
    if (dotted) return "polygon";
    return "generic";
}

}  // namespace

// --------------------------------------------------------------------------- Detector

Detector::Detector(std::vector<NamingProfile> profiles, DetectOptions options)
    : profiles_(std::move(profiles)), options_(options) {}

Result<DetectReport> Detector::detect_tree(const fs::path& root) const {
    ScopedTimer timer;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        return make_error(ErrorCode::NotFound, "not a directory", root.string());
    }

    DetectReport report;
    std::vector<std::string> depth_truncated;
    std::vector<fs::path> files = scan_files(root, options_, report.warnings,
                                             report.stats.files_scanned, depth_truncated);
    report.stats.directories_depth_limited = depth_truncated.size();
    if (!depth_truncated.empty()) {
        report.warnings.push_back("depth-truncated: " + std::to_string(depth_truncated.size()) +
                                  " directory(ies) below max_depth=" +
                                  std::to_string(options_.max_depth) +
                                  " were not scanned (raise --max-depth)");
        for (std::size_t i = 0; i < depth_truncated.size() && i < 5; ++i) {
            report.warnings.push_back("  depth-skipped: " + depth_truncated[i]);
        }
        if (depth_truncated.size() > 5) {
            report.warnings.push_back("  depth-skipped: ... " +
                                      std::to_string(depth_truncated.size() - 5) + " more");
        }
    }

    // ---- cache pass: trust fresh sidecars and skip re-detection for their files
    std::set<std::string> consumed;
    // Set names already owned by a fresh sidecar and that sidecar's confidence.
    // A re-detected fragment (files the sidecar does not cover) may only take
    // over the name when it is strictly better, so render-time leftovers cannot
    // clobber a fuller sidecar while a fuller re-detection can still heal a
    // stale low-confidence one.
    std::map<std::string, float> claimed_names;
    if (options_.cache == CachePolicy::Prefer) {
        std::map<std::string, std::vector<fs::path>> sidecars_by_dir;
        for (const auto& file : files) {
            const fs::path dir = file.parent_path();
            std::error_code ec2;
            for (const auto& entry : fs::directory_iterator(dir, ec2)) {
                if (entry.path().extension() == ".json" &&
                    entry.path().string().size() > 9 &&
                    entry.path().string().rfind(".pbr.json") ==
                        entry.path().string().size() - 9) {
                    sidecars_by_dir[dir.string()].push_back(entry.path());
                }
            }
        }
        for (auto& [dir, paths] : sidecars_by_dir) {
            std::sort(paths.begin(), paths.end());
            paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
            for (const auto& sidecar : paths) {
                auto cached = read_sidecar(sidecar);
                if (!cached.ok()) continue;
                auto fresh = sidecar_is_fresh(cached.value());
                if (!fresh.ok() || !fresh.value()) {
                    ++report.stats.sidecar_misses;
                    continue;
                }
                MaterialSet set = std::move(cached.value());
                for (const auto& binding : set.maps) {
                    consumed.insert(fs::path(binding.path).lexically_normal().string());
                }
                if (!set.name.empty()) claimed_names.insert_or_assign(set.name, set.confidence);
                ++report.stats.sidecar_hits;
                report.sets.push_back(std::move(set));
            }
        }
    }

    // ---- classification pass
    std::map<GroupKey, Group> groups;
    const bool only_cache = options_.cache == CachePolicy::Prefer;

    for (const auto& path : files) {
        if (only_cache && consumed.count(path.lexically_normal().string()) > 0) continue;

        ScannedFile file;
        file.path = path;
        file.filename = path.filename().string();
        file.stem = path.stem().string();
        file.tokens = split_tokens(file.stem);
        file.colorspace = ColorSpace::Linear;

        strip_resolution_tokens(file);

        // L1 first (O(1) hash lookups); L2 only if L1 misses.
        if (!match_alias(file, "")) {
            if (!match_regex(file, profiles_)) {
                file.role = TextureRole::Unknown;
            }
        }
        strip_inner_resolution_tokens(file);
        finalize_residual(file);

        GroupKey key;
        key.dir = path.parent_path().string();
        key.residual = file.residual_key;
        auto& group = groups[key];
        if (group.files.empty()) {
            group.key = key;
            group.display_name = file.residual_display;
            group.source_dir = key.dir;
        }
        group.files.push_back(std::move(file));
    }

    // Attach profile attribution per group, then materialise sets.
    for (auto& [key, group] : groups) {
        group.profile_id = detect_profile_id(group.files);
        // A group where every file failed role classification is not a material
        // set; report it as such instead of letting it fall through to the
        // low-confidence rejection (which used to hide whole non-latin folders).
        bool any_known = false;
        for (const auto& file : group.files) {
            if (file.role != TextureRole::Unknown) {
                any_known = true;
                break;
            }
        }
        if (!any_known) {
            report.warnings.push_back("unrecognized-group: " + group.display_name + " (" +
                                      std::to_string(group.files.size()) + " file(s) in " +
                                      group.source_dir + ")");
            continue;
        }
        MaterialSet set = build_set(group, options_);
        set.id = make_set_id(set.source_dir, set.name);
        set.detected_at_epoch = std::time(nullptr);

        if (set.confidence < options_.review_confidence) {
            report.warnings.push_back("rejected-low-confidence: " + set.name);
            continue;
        }

        // A fresh sidecar may already own this set name; only clobber it when
        // this re-detection is strictly more confident (heals stale subsets,
        // blocks render-time leftovers from degrading a fuller sidecar).
        const auto claimed = claimed_names.find(set.name);
        if (options_.cache != CachePolicy::Disabled &&
            (claimed == claimed_names.end() || set.confidence > claimed->second)) {
            auto wrote = write_sidecar(set);
            if (wrote.ok()) {
                set.sidecar_path = wrote.value();
            } else {
                report.warnings.push_back("sidecar-write-failed: " + wrote.error().context + " (" +
                                           wrote.error().message + ")");
            }
        }
        report.sets.push_back(std::move(set));
    }

    std::sort(report.sets.begin(), report.sets.end(),
              [](const MaterialSet& a, const MaterialSet& b) { return a.name < b.name; });

    report.stats.sets_found = report.sets.size();
    report.stats.elapsed_ms = timer.elapsed_ms();
    return report;
}

Result<MaterialSet> Detector::detect_set(const fs::path& dir) const {
    auto report = detect_tree(dir);
    if (!report.ok()) return report.error();
    if (report.value().sets.empty()) {
        return make_error(ErrorCode::NotFound, "no material set detected", dir.string());
    }
    // Prefer the set whose name matches the directory name; otherwise take the
    // highest-confidence set. Cache-pass sets are pushed first, so a stale
    // low-confidence sidecar must not shadow a fresh full re-detection.
    const std::string dir_name = dir.filename().string();
    for (auto& set : report.value().sets) {
        if (set.name == dir_name) return set;
    }
    const MaterialSet* best = &report.value().sets.front();
    for (const auto& set : report.value().sets) {
        if (set.confidence > best->confidence) best = &set;
    }
    return *best;
}

Result<MaterialSet> Detector::override_role(MaterialSet set, TextureRole role,
                                            const std::string& texture_path) const {
    MapBinding binding;
    binding.role = role;
    binding.path = texture_path;
    std::error_code ec;
    binding.relative_path = fs::relative(texture_path, set.source_dir, ec).string();
    if (ec) binding.relative_path = texture_path;
    binding.colorspace = default_colorspace(role);
    binding.confidence = 1.0f;
    binding.matched_rule = "manual-override";
    binding.evidence = "manual";
    binding.channel_mask = 0xF;

    set.maps.erase(std::remove_if(set.maps.begin(), set.maps.end(),
                                  [role](const MapBinding& m) {
                                      return m.role == role && m.channel_mask == 0xF;
                                  }),
                   set.maps.end());
    set.maps.insert(set.maps.begin(), std::move(binding));
    set.warnings.push_back(std::string("manual-override: ") + to_string(role));

    if (options_.cache != CachePolicy::Disabled) {
        auto wrote = write_sidecar(set);
        if (wrote.ok()) set.sidecar_path = wrote.value();
    }
    return set;
}

}  // namespace sbp
