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
#include <string>
#include <string_view>
#include <unordered_map>

#include "sbp/core/log.hpp"
#include "sbp/core/paths.hpp"
#include "sbp/pbr/name_match.hpp"
#include "sbp/pbr/serializer.hpp"

namespace fs = std::filesystem;

namespace sbp {

namespace {

// --------------------------------------------------------------------------- string helpers

std::string lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// --------------------------------------------------------------------------- role helpers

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
    // Baseline TIFF only (magic 42): that is exactly what tiff_io.cpp decodes.
    // BigTIFF (43) is a different container and would be accepted here only to
    // fail at render time, so it stays rejected.
    const bool tiff_le = header[0] == 'I' && header[1] == 'I' && header[2] == 42 && header[3] == 0;
    const bool tiff_be = header[0] == 'M' && header[1] == 'M' && header[2] == 0 && header[3] == 42;
    return png || jpg || exr || bmp || hdr || tiff_le || tiff_be;
}

struct ScannedFile {
    fs::path path;
    std::string filename;
    std::string stem;
    std::string residual_key;          // case/separator-insensitive grouping key
    std::string residual_display;      // stem with the matched tokens removed
    TextureRole role = TextureRole::Unknown;
    float confidence = 0.0f;
    float specificity = 1.0f;
    std::string rule_id;
    std::string evidence;
    std::string rule_source;      // profile id of the winning fallback rule, if any
    ColorSpace colorspace = ColorSpace::Linear;
    bool had_resolution = false;
    int resolution = 0;                // pixels, from any `_1k` / `_2048` style token
    int format = 0;                    // see format_priority()
    std::string udim;                  // UDIM tile index, empty when absent
    std::vector<PackedChannel> packed;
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

/// Primary path: the flat keyword table in `sbp/pbr/name_match.hpp`.
///
/// Every naming style lands here -- `T_Rock_BC_4K`, `base color`, `BaseColor`,
/// `wood_diffuse_1k`. The table is vendor-neutral on purpose: no per-vendor
/// profile decides *whether* a token may match, only the token itself does.
bool classify_keyword(ScannedFile& file) {
    const NameMatch match = match_texture_name(file.filename);
    if (!match.matched || match.role == TextureRole::Unknown) return false;

    file.role = match.role;
    file.packed = match.packed;
    file.specificity = match.specificity;
    file.confidence = match.specificity;
    file.rule_id = "keyword:" + match.keyword;
    file.evidence = "token:" + match.keyword;
    // The tangent-space convention has to survive into the evidence: the
    // renderer flips the normal's green channel by looking for "dx" here.
    if (!match.convention.empty()) file.evidence += " (" + match.convention + ")";
    file.colorspace = default_colorspace(match.role);
    file.format = match.format_priority;
    file.udim = match.udim;
    file.had_resolution = match.resolution != 0;
    file.resolution = match.resolution;

    const std::string residual = match.leftover.empty() ? file.stem : match.leftover;
    file.residual_display = residual;
    file.residual_key = normalize_name(residual).text;
    return true;
}

void trim_separators(std::string& s) {
    auto is_sep = [](char c) {
        return c == '_' || c == '-' || c == ' ' || c == '.';
    };
    while (!s.empty() && is_sep(s.front())) s.erase(s.begin());
    while (!s.empty() && is_sep(s.back())) s.pop_back();
}

/// Fallback: profile rules describe layouts the keyword table cannot (hashed
/// suffixes, language-specific tokens). Only consulted when no keyword matched.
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
            file.packed = rule.packed_channels.empty()
                              ? std::vector<PackedChannel>{}
                              : parse_packed_channels(rule.packed_channels);
            file.specificity = 0.85f;
            file.confidence = rule.weight * 0.85f;
            file.colorspace = rule.colorspace;
            file.rule_id = rule.id;
            file.evidence = "regex:" + rule.id;
            file.rule_source = profile.id;
            file.format = format_priority(fs::path(file.filename).extension().string());

            // Drop the matched text from the stem so the residual still names the
            // material rather than the whole file.
            std::string residual = file.stem;
            const std::string matched_text = found.str();
            if (const std::size_t at = residual.find(matched_text); at != std::string::npos) {
                residual.erase(at, matched_text.size());
            }
            trim_separators(residual);
            if (residual.empty()) residual = file.stem;
            file.residual_display = residual;
            file.residual_key = normalize_name(residual).text;
            return true;
        }
    }
    return false;
}

/// True when `needle` occurs in `lower_name` as a whole token: `_demo_`,
/// `-demo-`, `(demo)` and leading/trailing positions count, `demolition` does
/// not. Used for words that are too short to match as plain substrings.
bool has_whole_token(const std::string& lower_name, std::string_view needle) {
    const auto is_word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t at = lower_name.find(needle); at != std::string::npos;
         at = lower_name.find(needle, at + 1)) {
        const bool left_ok = at == 0 || !is_word(lower_name[at - 1]);
        const std::size_t after = at + needle.size();
        const bool right_ok = after >= lower_name.size() || !is_word(lower_name[after]);
        if (left_ok && right_ok) return true;
    }
    return false;
}

bool is_ignored_name(const std::string& lower_name) {
    static const std::array<const char*, 9> kIgnore{
        "preview", "thumbnail", "thumb", "screenshot", "render", "wireframe",
        "uv",      "checker",   "icon"};
    for (const char* needle : kIgnore) {
        if (lower_name.find(needle) != std::string::npos) return true;
    }
    // Demo files are finished renders shipped beside the maps, not maps:
    // `ForestFloor-01_Demo-08-gloss.jpg` must not turn into a `-gloss` set.
    // Token-anchored so real asset names such as `DEMOLITION-01` survive.
    if (has_whole_token(lower_name, "demo")) return true;
    return false;
}

/// Directories that hold finished renders rather than maps. Real Displacement
/// libraries ship `DEMOS` / `Previews` trees whose plain names (`SOIL-01_09.jpg`)
/// carry no map keyword, so name filtering cannot catch them: skip the folder.
bool is_ignored_folder(const std::string& lower_name) {
    static const std::array<const char*, 9> kIgnore{
        "demo",    "demos",      "preview",     "previews",    "render",
        "renders", "screenshot", "screenshots", "thumbnails"};
    for (const char* needle : kIgnore) {
        if (lower_name == needle) return true;
    }
    return false;
}

std::vector<fs::path> scan_files(const fs::path& root, const DetectOptions& options,
                                 std::vector<std::string>& warnings, std::size_t& scanned,
                                 std::vector<std::string>& depth_truncated,
                                 std::vector<std::string>& ignored_folders) {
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
                if (is_ignored_folder(lower_copy(name))) {
                    ignored_folders.push_back(p.string());
                    continue;
                }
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
        if (rel_ec || rel.empty()) return path_utf8(fs::path(absolute_path).filename());
        return path_utf8(rel);
    };

    // Order the files before binding: when a role has several candidates the
    // first binding is the one `find(role)` returns, so the winner has to be
    // decided here rather than by directory-scan order. Highest resolution
    // first, then dedicated maps over packed maps, then the richer container
    // format (EXR > TIFF > PNG > TGA > JPG), then confidence, then name.
    std::vector<ScannedFile> ordered(group.files.begin(), group.files.end());
    std::stable_sort(ordered.begin(), ordered.end(), [](const ScannedFile& a, const ScannedFile& b) {
        if (a.role != b.role) return static_cast<int>(a.role) < static_cast<int>(b.role);
        if (a.resolution != b.resolution) return a.resolution > b.resolution;
        const bool a_packed = !a.packed.empty();
        const bool b_packed = !b.packed.empty();
        if (a_packed != b_packed) return !a_packed;
        if (a.format != b.format) return a.format > b.format;
        if (a.confidence != b.confidence) return a.confidence > b.confidence;
        return a.filename < b.filename;
    });

    // Expand packed maps into per-channel bindings.
    for (const auto& file : ordered) {
        if (file.role == TextureRole::Unknown) continue;
        if (!file.packed.empty() && options.split_packed_maps) {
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
        binding.confidence = file.confidence;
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
            // Only genuine resolution variants are worth a warning. A packed map
            // next to a dedicated one (`_arm_1k.jpg` beside `_rough_1k.exr`) is a
            // different thing entirely and used to be reported as a variant.
            bool distinct = false;
            for (std::size_t k = i + 1; k < j; ++k) {
                if (set.maps[k].relative_path == primary.relative_path) continue;
                if (set.maps[k].channel_mask != primary.channel_mask) continue;
                if (set.maps[k].resolution == primary.resolution) continue;
                distinct = true;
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
            set.warnings.push_back("unmatched-file: " + relativize(file.path.string()));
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

/// Factual attribution: which fallback rule file contributed, if any.
///
/// Earlier revisions *guessed a vendor* from layout hints (`T_` prefix -> fab,
/// a resolution token -> polyhaven, dashes -> polygon, PascalCase -> gsg) and let
/// that guess gate matching. Cosmetic conventions are not provenance, and the
/// guess made one naming style look "supported" while silently dropping others.
/// The keyword table is vendor-neutral, so nothing is inferred any more: this is
/// either the id of the profile whose rule actually matched, "mixed", or
/// "generic" when the keyword table did all the work.
std::string detect_rule_source(const std::vector<ScannedFile>& files) {
    std::string source;
    for (const auto& file : files) {
        if (file.rule_source.empty()) continue;
        if (source.empty()) {
            source = file.rule_source;
        } else if (source != file.rule_source) {
            return "mixed";
        }
    }
    return source.empty() ? "generic" : source;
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
    std::vector<std::string> ignored_folders;
    std::vector<fs::path> files = scan_files(root, options_, report.warnings,
                                             report.stats.files_scanned, depth_truncated,
                                             ignored_folders);
    if (!ignored_folders.empty()) {
        report.warnings.push_back("ignored-folder: " + std::to_string(ignored_folders.size()) +
                                  " demo/preview directory(ies) skipped");
        for (std::size_t i = 0; i < ignored_folders.size() && i < 5; ++i) {
            report.warnings.push_back("  folder-skipped: " + ignored_folders[i]);
        }
        if (ignored_folders.size() > 5) {
            report.warnings.push_back("  folder-skipped: ... " +
                                      std::to_string(ignored_folders.size() - 5) + " more");
        }
    }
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
        // Labels are UTF-8 so CJK map names match the keyword table; the I/O
        // path below stays native (`std::ifstream` takes ANSI on Windows).
        file.filename = path_utf8(path.filename());
        file.stem = path_utf8(path.stem());
        file.colorspace = ColorSpace::Linear;
        file.format = format_priority(path.extension().string());

        // Keyword table first (vendor-neutral); profile rules only as a fallback
        // for layouts the table cannot describe.
        if (!classify_keyword(file) && !match_regex(file, profiles_)) {
            file.role = TextureRole::Unknown;
            file.residual_display = file.stem;
            file.residual_key = normalize_name(file.stem).text;
        }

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
        group.profile_id = detect_rule_source(group.files);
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
