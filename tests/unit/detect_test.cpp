// SPDX-License-Identifier: MIT
//
// Detector regression tests. Each block encodes a defect that shipped and was
// fixed, so the naming rules cannot silently regress:
//   - `_4K` / `_2K` (uppercase K) must stay a single resolution token, otherwise
//     one texture set splinters into one pseudo-set per file
//   - a regex (L2) hit must trim the map tag from the residual, just like L1
//   - max_depth is honoured and truncation is reported, never silent
//   - a folder where nothing classifies is reported as unrecognized-group
//   - auto_accept_confidence / max_files_per_set are actually wired up
//
// Only the 8-byte PNG signature is written: detection reads headers, not pixels.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "sbp/api.hpp"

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

void write_stub_png(const fs::path& path) {
    std::error_code mk_ec;
    fs::create_directories(path.parent_path(), mk_ec);
    const unsigned char signature[12] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 0};
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(signature), sizeof(signature));
}

/// Writes `names` as stub PNGs into `dir`.
void make_dir(const fs::path& dir, const std::vector<std::string>& names) {
    fs::create_directories(dir);
    for (const auto& name : names) write_stub_png(dir / name);
}

bool has_warning(const std::vector<std::string>& warnings, const std::string& needle) {
    for (const auto& warning : warnings) {
        if (warning.find(needle) != std::string::npos) return true;
    }
    return false;
}

const sbp::MaterialSet* find_by_dir(const sbp::DetectReport& report, const fs::path& dir) {
    const std::string want = dir.filename().string();
    for (const auto& set : report.sets) {
        if (fs::path(set.source_dir).filename().string() == want) return &set;
    }
    return nullptr;
}

std::size_t count_role(const sbp::MaterialSet& set, sbp::TextureRole role) {
    std::size_t n = 0;
    for (const auto& binding : set.maps) {
        if (binding.role == role) ++n;
    }
    return n;
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "sbp_detect_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    sbp::DetectOptions options;
    options.cache = sbp::CachePolicy::Disabled;

    // ---- uppercase resolution tokens must not fragment a set
    {
        const fs::path fab = root / "fab_upper";
        make_dir(fab, {"T_Rock_Moss_BC_4K.png", "T_Rock_Moss_N_4K.png",
                       "T_Rock_Moss_R_4K.png", "T_Rock_Moss_M_4K.png"});
        const fs::path poly = root / "poly_upper";
        make_dir(poly, {"brick_wall_02-basecolor-2K.png", "brick_wall_02-normal-2K.png",
                        "brick_wall_02-roughness-2K.png", "brick_wall_02-ao-2K.png"});

        auto report = sbp::detect_folder(root.string(), options);
        check(report.ok(), "detect_folder on a mixed library succeeds");
        if (report.ok()) {
            const auto& r = report.value();
            const auto* fab_set = find_by_dir(r, fab);
            check(fab_set != nullptr, "_4K fab set is detected as one set, not four");
            if (fab_set != nullptr) {
                check(fab_set->name == "T_Rock_Moss",
                      "_4K fab set keeps the asset name as its residual");
                check(fab_set->maps.size() == 4, "_4K fab set binds all four roles");
                check(count_role(*fab_set, sbp::TextureRole::BaseColor) == 1,
                      "_4K fab set binds exactly one BC");
                check(count_role(*fab_set, sbp::TextureRole::Normal) == 1,
                      "_4K fab set binds exactly one normal");
            }
            const auto* poly_set = find_by_dir(r, poly);
            check(poly_set != nullptr, "-2K polygon set is detected as one set");
            if (poly_set != nullptr) {
                check(poly_set->name == "brick_wall_02",
                      "-2K polygon set keeps the asset name as its residual");
                check(poly_set->maps.size() == 4, "-2K polygon set binds all four roles");
            }
        }
    }

    // ---- a fully unrecognized folder is reported, not silently dropped
    {
        // CJK file names: the literal is UTF-8, so the path must be built through
        // u8path / u8 literals -- a plain narrow fs::path would reinterpret these
        // bytes as the ANSI code page on Windows and throw.
        const fs::path cjk = root / "cjk";
        fs::create_directories(cjk);
        write_stub_png(cjk / fs::path(u8"wood_基础色.png"));
        write_stub_png(cjk / fs::path(u8"wood_法线.png"));
        auto report = sbp::detect_folder(root.string(), options);
        check(report.ok(), "detect_folder tolerates unclassifiable names");
        if (report.ok()) {
            check(find_by_dir(report.value(), cjk) == nullptr,
                  "an unclassifiable folder produces no material set");
            check(has_warning(report.value().warnings, "unrecognized-group"),
                  "an unclassifiable folder is reported as unrecognized-group");
        }
    }

    // ---- recursion depth: honoured, and truncation is announced
    {
        const fs::path tree = root / "depth";
        make_dir(tree / "l1", {"wood_BaseColor.png", "wood_Normal.png"});
        make_dir(tree / "l2" / "l2b", {"wood_BaseColor.png", "wood_Normal.png"});
        make_dir(tree / "l3" / "l3b" / "l3c", {"wood_BaseColor.png", "wood_Normal.png"});
        make_dir(tree / "l4" / "l4b" / "l4c" / "l4d", {"wood_BaseColor.png", "wood_Normal.png"});

        sbp::DetectOptions shallow = options;
        shallow.max_depth = 3;
        auto shallow_report = sbp::detect_folder(tree.string(), shallow);
        check(shallow_report.ok(), "depth-limited detection succeeds");
        if (shallow_report.ok()) {
            check(shallow_report.value().stats.sets_found == 3,
                  "default max_depth=3 scans three directory levels");
            check(shallow_report.value().stats.directories_depth_limited == 1,
                  "the truncated directory is counted");
            check(has_warning(shallow_report.value().warnings, "depth-truncated"),
                  "depth truncation produces a warning instead of silence");
        }

        sbp::DetectOptions deep = options;
        deep.max_depth = 8;
        auto deep_report = sbp::detect_folder(tree.string(), deep);
        check(deep_report.ok(), "deep detection succeeds");
        if (deep_report.ok()) {
            check(deep_report.value().stats.sets_found == 4,
                  "--max-depth 8 reaches the fourth level");
            check(deep_report.value().stats.directories_depth_limited == 0,
                  "no truncation is reported when the depth is sufficient");
        }

        sbp::DetectOptions flat = options;
        flat.max_depth = 0;
        auto flat_report = sbp::detect_folder(tree.string(), flat);
        check(flat_report.ok(), "max_depth=0 detection succeeds");
        if (flat_report.ok()) {
            check(flat_report.value().stats.sets_found == 0,
                  "max_depth=0 scans only the root, which holds no textures");
            check(flat_report.value().stats.directories_depth_limited == 4,
                  "max_depth=0 counts every immediate subdirectory as skipped");
        }
    }

    // ---- auto_accept_confidence and max_files_per_set are wired up
    {
        // The fab single-letter codes carry specificity 0.6, so this set lands
        // below any sane accept threshold and exercises the warning path.
        const fs::path low = root / "fab_upper";

        sbp::DetectOptions strict = options;
        strict.auto_accept_confidence = 0.99f;
        auto strict_report = sbp::detect_folder(low.string(), strict);
        bool flagged = false;
        if (strict_report.ok()) {
            for (const auto& set : strict_report.value().sets) {
                if (has_warning(set.warnings, "low-confidence-set")) flagged = true;
            }
        }
        check(flagged, "auto_accept_confidence raises low-confidence-set");

        sbp::DetectOptions lax = options;
        lax.auto_accept_confidence = 0.1f;
        auto lax_report = sbp::detect_folder(low.string(), lax);
        bool quiet = true;
        if (lax_report.ok()) {
            for (const auto& set : lax_report.value().sets) {
                if (has_warning(set.warnings, "low-confidence-set")) quiet = false;
            }
        }
        check(quiet, "auto_accept_confidence suppresses the warning when lowered");

        const fs::path packed = root / "packed";
        make_dir(packed, {"sand_BaseColor.png", "sand_ORM.png", "sand_Normal.png"});
        auto packed_report = sbp::detect_folder(packed.string(), options);
        std::size_t channels = 0;
        if (packed_report.ok()) {
            for (const auto& set : packed_report.value().sets) {
                channels = count_role(set, sbp::TextureRole::Metallic);
            }
        }
        check(channels == 1, "packed ORM still expands into a metallic binding");

        sbp::DetectOptions few = options;
        few.max_files_per_set = 2;
        auto few_report = sbp::detect_folder(packed.string(), few);
        bool too_many = false;
        if (few_report.ok()) {
            for (const auto& set : few_report.value().sets) {
                if (has_warning(set.warnings, "set-too-many-files")) too_many = true;
            }
        }
        check(too_many, "max_files_per_set flags oversized groups");
    }

    fs::remove_all(root, ec);
    if (g_failures == 0) {
        std::printf("\nall detection checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}
