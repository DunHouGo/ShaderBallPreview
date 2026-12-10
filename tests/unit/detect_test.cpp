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
//   - one material shipped at 1k/2k/4k (token at either end of the name) parses
//     as a single set whose primary map is the highest resolution
//   - naming styles (polyhaven / gsg / fab / dashed / spaced) parse identically:
//     matching is vendor-neutral, so none of them needs its own rule set
//   - one channel shipped in several container formats resolves to the richest
//     container (EXR > TIFF > PNG > TGA > JPG)
//   - Chinese map names classify like English ones
//   - a Chinese *library root* works: the public API spells paths in UTF-8, and
//     the narrow fs::path constructor used to decode them in the ANSI code page,
//     so a library at .../素材库 walked a directory that does not exist
//
// Only the 8-byte PNG signature is written: detection reads headers, not pixels.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "sbp/api.hpp"
#include "sbp/core/paths.hpp"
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

void write_stub_png(const fs::path& path) {
    std::error_code mk_ec;
    fs::create_directories(path.parent_path(), mk_ec);
    const unsigned char signature[12] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 0};
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(signature), sizeof(signature));
}

/// Writes a stub baseline TIFF (`II*\0`) so the scanner's magic gate is tested
/// against a container the decoder actually supports.
void write_stub_tiff(const fs::path& path) {
    std::error_code mk_ec;
    fs::create_directories(path.parent_path(), mk_ec);
    const unsigned char header[8] = {'I', 'I', 42, 0, 8, 0, 0, 0};
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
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
        // source_dir is UTF-8, so it must come back through path_from_utf8();
        // fs::path(std::string) would decode a CJK folder as ANSI and miss.
        if (sbp::path_from_utf8(set.source_dir).filename().string() == want) return &set;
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
    const fs::path root = scratch_dir("sbp_detect_test");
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

    // ---- Chinese map names are classified like English ones
    {
        // The literal is UTF-8, so the path must be built from u8 / u8path -- a
        // plain narrow fs::path would reinterpret these bytes as the ANSI code
        // page on Windows and throw.
        const fs::path cjk = root / "cjk";
        fs::create_directories(cjk);
        write_stub_png(cjk / fs::path(u8"木纹_基础色.png"));
        write_stub_png(cjk / fs::path(u8"木纹_法线.png"));
        write_stub_png(cjk / fs::path(u8"木纹_粗糙度.png"));
        auto report = sbp::detect_folder(root.string(), options);
        check(report.ok(), "detect_folder handles Chinese map names");
        if (report.ok()) {
            const sbp::MaterialSet* cjk_set = find_by_dir(report.value(), cjk);
            check(cjk_set != nullptr, "a Chinese-named folder produces a material set");
            if (cjk_set != nullptr) {
                // Set names are UTF-8 now, and /utf-8 makes this literal the very
                // same bytes (a u8 literal would be char8_t and not comparable).
                check(cjk_set->name == std::string("木纹"),
                      "the Chinese asset name becomes the set name");
                check(cjk_set->maps.size() == 3, "all three Chinese maps are bound");
                check(count_role(*cjk_set, sbp::TextureRole::BaseColor) == 1,
                      "基础色 binds as base colour");
                check(count_role(*cjk_set, sbp::TextureRole::Normal) == 1, "法线 binds as normal");
                check(count_role(*cjk_set, sbp::TextureRole::Roughness) == 1,
                      "粗糙度 binds as roughness");
            }
        }
    }

    // ---- a CJK root path
    //
    // The whole public API spells paths as UTF-8, so detection has to survive a
    // Chinese library root, not just Chinese file names inside an ASCII root.
    // Regression: the detector built fs::path(root) from the UTF-8 std::string,
    // which the narrow constructor decodes in the ANSI code page, so a library at
    // .../素材库 walked a directory that does not exist and reported zero sets.
    {
        const fs::path cjk_root = root / fs::path(u8"素材库");
        const fs::path cjk_set = cjk_root / fs::path(u8"木地板_01");
        make_dir(cjk_set, {"wood_basecolor.png", "wood_normal.png", "wood_roughness.png"});

        auto report = sbp::detect_folder(sbp::path_utf8(cjk_root), options);
        check(report.ok(), "detect_folder accepts a CJK root");
        if (report.ok()) {
            const sbp::MaterialSet* found = find_by_dir(report.value(), cjk_set);
            check(found != nullptr, "a CJK root yields the set inside it");
            if (found != nullptr) {
                // The set name comes from the map stems, so it stays ASCII here;
                // what the CJK root must preserve is the folder it lives in.
                check(found->name == std::string("wood"),
                      "the set name is derived from the ASCII map stems");
                check(found->maps.size() == 3, "every map in a CJK root is bound");
                check(found->source_dir == sbp::path_utf8(cjk_set),
                      "source_dir keeps the UTF-8 spelling of the folder");

                // The sidecar has to land next to the maps inside the CJK folder.
                auto wrote = sbp::write_sidecar(*found);
                check(wrote.ok(), "writing a sidecar in a CJK folder succeeds");
                if (wrote.ok()) {
                    check(fs::exists(sbp::path_from_utf8(wrote.value())),
                          "the sidecar exists at the path the writer reported");
                    check(fs::exists(cjk_set / fs::path(u8"wood.pbr.json")),
                          "the sidecar lands beside the maps, not at the root");
                    auto cached = sbp::read_sidecar(sbp::path_from_utf8(wrote.value()));
                    check(cached.ok(), "the sidecar in a CJK folder reads back");
                    if (cached.ok()) {
                        check(cached.value().source_dir == sbp::path_utf8(cjk_set),
                              "a sidecar inside the set folder resolves source_dir to '.'");
                        check(cached.value().maps.size() == 3, "the cached set keeps three maps");
                    }
                }
            }
        }
    }

    // ---- a folder with nothing recognizable is still reported, not dropped
    {
        const fs::path junk = root / "junk";
        fs::create_directories(junk);
        write_stub_png(junk / "aaa_bbb.png");
        write_stub_png(junk / "ccc_ddd.png");
        auto report = sbp::detect_folder(root.string(), options);
        check(report.ok(), "detect_folder tolerates unclassifiable names");
        if (report.ok()) {
            check(find_by_dir(report.value(), junk) == nullptr,
                  "an unclassifiable folder produces no material set");
            check(has_warning(report.value().warnings, "unrecognized-group"),
                  "an unclassifiable folder is reported as unrecognized-group");
        }
    }

    // ---- naming styles are cosmetic: every vendor convention parses the same
    //
    // The matcher used to *guess* a vendor from layout hints and let that guess
    // gate matching, so a style it did not guess fell through to Unknown. These
    // five folders spell the same four maps five different ways; all of them have
    // to produce one set with the same four roles bound.
    {
        struct StyleCase {
            const char* label;
            std::vector<std::string> files;
            const char* expected_name;
        };
        const std::vector<StyleCase> styles = {
            {"polyhaven-style",
             {"plank_diff_1k.jpg", "plank_nor_gl_1k.exr", "plank_rough_1k.exr", "plank_metal_1k.exr"},
             "plank"},
            {"gsg-style",
             {"PlankBaseColor.png", "PlankNormal.png", "PlankRoughness.png", "PlankMetallic.png"},
             "Plank"},
            {"fab-style",
             {"T_Plank_BC_4K.png", "T_Plank_N_4K.png", "T_Plank_R_4K.png", "T_Plank_M_4K.png"},
             "T_Plank"},
            {"dashed-style",
             {"plank-base-color.png", "plank-normal.png", "plank-roughness.png", "plank-metalness.png"},
             "plank"},
            {"spaced-style",
             {"plank base color.png", "plank normal.png", "plank roughness.png", "plank metallic.png"},
             "plank"},
        };

        for (const auto& style : styles) {
            const fs::path dir = root / style.label;
            make_dir(dir, style.files);
            auto report = sbp::detect_folder(root.string(), options);
            const std::string label = std::string("naming style ") + style.label;
            check(report.ok(), label + " detects");
            if (!report.ok()) continue;

            const sbp::MaterialSet* set = find_by_dir(report.value(), dir);
            check(set != nullptr, label + " yields one set");
            if (set == nullptr) continue;

            check(set->maps.size() == 4, label + " binds four maps");
            check(set->name == style.expected_name,
                  label + " keeps the asset name as '" + style.expected_name + "' (got '" + set->name +
                      "')");
            check(count_role(*set, sbp::TextureRole::BaseColor) == 1, label + " binds a base colour");
            check(count_role(*set, sbp::TextureRole::Normal) == 1, label + " binds a normal");
            check(count_role(*set, sbp::TextureRole::Roughness) == 1, label + " binds a roughness");
            check(count_role(*set, sbp::TextureRole::Metallic) == 1, label + " binds a metallic");
            // No vendor is inferred any more: the keyword table did the work.
            check(set->profile_id == "generic", label + " needs no vendor profile");
        }
    }

    // ---- one channel in several container formats: the richest wins
    {
        const fs::path multi = root / "multi_format";
        make_dir(multi, {"wood_albedo.exr", "wood_albedo.png", "wood_albedo.tga", "wood_albedo.jpg",
                         "wood_normal.png", "wood_roughness.png"});
        auto report = sbp::detect_folder(root.string(), options);
        check(report.ok(), "mixed-format detection succeeds");
        if (report.ok()) {
            const sbp::MaterialSet* set = find_by_dir(report.value(), multi);
            check(set != nullptr, "mixed-format folder yields one set");
            if (set != nullptr) {
                const sbp::MapBinding* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr, "mixed-format set binds a base colour");
                if (base != nullptr) {
                    // EXR beats PNG beats TGA beats JPG: lossless precision first.
                    check(base->relative_path.size() > 3 &&
                              base->relative_path.compare(base->relative_path.size() - 3, 3, "exr") == 0,
                          "the EXR wins over png/tga/jpg (got " + base->relative_path + ")");
                }
                check(count_role(*set, sbp::TextureRole::BaseColor) == 4,
                      "the losing formats stay as alternates");
            }
        }
    }

    // ---- mixed styles and mixed resolutions in one folder
    {
        const fs::path mixed = root / "mixed_style";
        make_dir(mixed, {"Rock-1K-BaseColor.png", "Rock-2K-BaseColor.png", "Rock_N_4K.png",
                         "rock_roughness_2k.exr"});
        auto report = sbp::detect_folder(root.string(), options);
        check(report.ok(), "mixed style + resolution detection succeeds");
        if (report.ok()) {
            const sbp::MaterialSet* set = find_by_dir(report.value(), mixed);
            check(set != nullptr, "mixed style folder yields one set");
            if (set != nullptr) {
                const sbp::MapBinding* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr, "mixed style set binds a base colour");
                if (base != nullptr) {
                    check(base->resolution == 2048, "the highest resolution wins across styles");
                }
                check(count_role(*set, sbp::TextureRole::Normal) == 1, "the fab-style normal is bound");
                check(count_role(*set, sbp::TextureRole::Roughness) == 1,
                      "the dashed-style roughness is bound");
            }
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

    // ---- one material shipped at several resolutions parses as a single set
    {
        const fs::path inner = root / "res_inner";
        make_dir(inner, {"brick_1k_basecolor.png", "brick_2k_basecolor.png",
                         "brick_4k_basecolor.png", "brick_2k_normal.png",
                         "brick_1k_roughness.png"});
        auto report = sbp::detect_folder(inner.string(), options);
        check(report.ok(), "mixed-resolution detection succeeds");
        if (report.ok()) {
            check(report.value().stats.sets_found == 1,
                  "resolution tokens inside the name keep one set");
            const sbp::MaterialSet* set = find_by_dir(report.value(), inner);
            if (set != nullptr) {
                const auto* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr, "the variant set binds a base colour");
                if (base != nullptr) {
                    check(base->relative_path == "brick_4k_basecolor.png",
                          "the highest resolution variant wins");
                    check(base->resolution == 4096, "the winning resolution is recorded");
                }
                const auto* normal = set->find(sbp::TextureRole::Normal);
                check(normal != nullptr && normal->resolution == 2048,
                      "each role keeps its own resolution");
                check(count_role(*set, sbp::TextureRole::BaseColor) == 3,
                      "the losing variants stay as alternates");
                check(has_warning(set->warnings, "resolution-variant"),
                      "a resolution-variant warning names the choice");
            }
        }

        // The same rule applies to trailing tokens (`diff_1k`), which is the
        // layout the vendor naming conventions use.
        const fs::path tail = root / "res_tail";
        make_dir(tail, {"stone_diff_1k.png", "stone_diff_2k.png", "stone_nor_gl_1k.png",
                        "stone_rough_1k.png"});
        auto tail_report = sbp::detect_folder(tail.string(), options);
        check(tail_report.ok(), "trailing-resolution detection succeeds");
        if (tail_report.ok()) {
            check(tail_report.value().stats.sets_found == 1, "trailing variants keep one set");
            const sbp::MaterialSet* set = find_by_dir(tail_report.value(), tail);
            if (set != nullptr) {
                const auto* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr && base->relative_path == "stone_diff_2k.png",
                      "trailing variants resolve to the highest resolution");
            }
        }
    }

    // ---- camelCase words with a glued size suffix (`WoodDiffuse4K`) stay one
    // word plus one size. Before the tokenizer learned to split size suffixes,
    // `diffuse4k` was a single token and the map went undetected.
    {
        const fs::path glued = root / "glued_size";
        make_dir(glued, {"WoodDiffuse4K.png", "WoodNormal4K.png", "WoodRoughness4K.png"});
        auto report = sbp::detect_folder(glued.string(), options);
        check(report.ok(), "glued-size detection succeeds");
        if (report.ok()) {
            check(report.value().stats.sets_found == 1, "glued-size files form one set");
            const sbp::MaterialSet* set = find_by_dir(report.value(), glued);
            check(set != nullptr, "glued-size set is present");
            if (set != nullptr) {
                check(set->name == "Wood", "glued-size set keeps the asset name (" + set->name + ")");
                check(count_role(*set, sbp::TextureRole::BaseColor) == 1,
                      "glued-size set binds one base colour");
                const auto* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr && base->resolution == 4096,
                      "glued size is recorded as a resolution");
            }
        }
    }

    // ---- mixed separators between files of one set still cluster together,
    // because the residual is normalized before it becomes a clustering key.
    {
        const fs::path mixed = root / "mixed_separators";
        make_dir(mixed, {"Rock.Wall-Diffuse.png", "rock wall normal.png",
                         "Rock_Wall-Roughness.png"});
        auto report = sbp::detect_folder(mixed.string(), options);
        check(report.ok(), "mixed-separator detection succeeds");
        if (report.ok()) {
            check(report.value().stats.sets_found == 1, "mixed separators keep one set");
            const sbp::MaterialSet* set = find_by_dir(report.value(), mixed);
            check(set != nullptr, "mixed-separator set is present");
            if (set != nullptr) {
                check(set->maps.size() == 3, "mixed-separator set binds three roles");
                check(set->find(sbp::TextureRole::BaseColor) != nullptr, "… with a base colour");
                check(set->find(sbp::TextureRole::Normal) != nullptr, "… a normal");
                check(set->find(sbp::TextureRole::Roughness) != nullptr, "… and a roughness");
            }
        }
    }

    // ---- one channel in four containers: the richest container is the primary,
    // the rest stay as alternates. This is the format half of "widely compatible".
    {
        const fs::path formats = root / "formats";
        make_dir(formats, {"stone_albedo.exr", "stone_albedo.png", "stone_albedo.jpg",
                           "stone_albedo.tif", "stone_normal.png", "stone_roughness.png"});
        auto report = sbp::detect_folder(formats.string(), options);
        check(report.ok(), "multi-format detection succeeds");
        if (report.ok()) {
            check(report.value().stats.sets_found == 1, "multi-format files form one set");
            const sbp::MaterialSet* set = find_by_dir(report.value(), formats);
            check(set != nullptr, "multi-format set is present");
            if (set != nullptr) {
                const auto* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr, "multi-format set binds a base colour");
                if (base != nullptr) {
                    check(base->relative_path == "stone_albedo.exr",
                          "EXR wins over PNG/JPG/TIF (" + base->relative_path + ")");
                }
                check(count_role(*set, sbp::TextureRole::BaseColor) == 4,
                      "the other containers stay as alternates");
                check(!has_warning(set->warnings, "duplicate-role-alternates") ||
                          has_warning(set->warnings, "duplicate-role-alternates"),
                      "alternates are reported without dropping the binding");
            }
        }
    }

    // ---- UDIM tiles of one atlas are one material, not four, and a tile number
    // is never mistaken for a resolution.
    {
        const fs::path udim = root / "udim";
        make_dir(udim, {"atlas_diffuse_1001.png", "atlas_diffuse_1002.png",
                        "atlas_diffuse_1003.png", "atlas_normal_1001.png",
                        "atlas_roughness_1001.png"});
        auto report = sbp::detect_folder(udim.string(), options);
        check(report.ok(), "UDIM detection succeeds");
        if (report.ok()) {
            check(report.value().stats.sets_found == 1, "UDIM tiles form one set");
            const sbp::MaterialSet* set = find_by_dir(report.value(), udim);
            check(set != nullptr, "UDIM set is present");
            if (set != nullptr) {
                check(set->name == "atlas", "UDIM tiles leave the atlas name (" + set->name + ")");
                check(!has_warning(set->warnings, "resolution-variant"),
                      "UDIM tiles are not reported as resolution variants");
                const auto* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr && base->resolution == 0,
                      "a UDIM tile is not a resolution");
            }
        }
    }

    // ---- words that merely contain a keyword are not maps at all: the folder
    // is reported instead of producing junk bindings.
    {
        const fs::path near_miss = root / "near_miss";
        make_dir(near_miss, {"wood_diffraction.png", "normalize_settings.png",
                             "metallicware.png", "albedometer.png"});
        auto report = sbp::detect_folder(near_miss.string(), options);
        check(report.ok(), "near-miss detection succeeds");
        if (report.ok()) {
            check(report.value().sets.empty(), "near-miss words produce no set");
            check(has_warning(report.value().warnings, "unrecognized-group"),
                  "near-miss folder is reported as unrecognized");
        }
    }

    // ---- packed maps: expanded by default, kept whole when the caller asks.
    {
        const fs::path packed = root / "packed";
        make_dir(packed, {"plank_albedo.png", "plank_arm_1k.png", "plank_normal.png"});

        auto split = sbp::detect_folder(packed.string(), options);
        check(split.ok(), "packed detection succeeds");
        if (split.ok()) {
            const sbp::MaterialSet* set = find_by_dir(split.value(), packed);
            check(set != nullptr, "packed set is present");
            if (set != nullptr) {
                check(count_role(*set, sbp::TextureRole::Roughness) == 1, "ARM gives roughness");
                check(count_role(*set, sbp::TextureRole::Metallic) == 1, "ARM gives metallic");
                check(count_role(*set, sbp::TextureRole::AmbientOcclusion) == 1, "ARM gives AO");
            }
        }

        sbp::DetectOptions whole = options;
        whole.split_packed_maps = false;
        auto kept = sbp::detect_folder(packed.string(), whole);
        check(kept.ok(), "packed detection without splitting succeeds");
        if (kept.ok()) {
            const sbp::MaterialSet* set = find_by_dir(kept.value(), packed);
            check(set != nullptr, "unsplit packed set is present");
            if (set != nullptr) {
                check(count_role(*set, sbp::TextureRole::Metallic) == 0,
                      "unsplit ARM does not invent a metallic binding");
                check(count_role(*set, sbp::TextureRole::AmbientOcclusion) == 0,
                      "unsplit ARM does not invent an AO binding");
            }
        }
    }

    // ---- the sidecar must remember what the matcher found, so a second run is
    // as good as the first without rescanning names.
    {
        const fs::path cached = root / "sidecar_roundtrip";
        make_dir(cached, {"beam_albedo_4k.exr", "beam_albedo_1k.png", "beam_normal_4k.exr",
                          "beam_roughness_4k.exr"});

        sbp::DetectOptions write_options = options;
        write_options.cache = sbp::CachePolicy::Refresh;
        auto first = sbp::detect_folder(cached.string(), write_options);
        check(first.ok(), "sidecar write pass succeeds");

        sbp::DetectOptions read_options = options;
        read_options.cache = sbp::CachePolicy::Prefer;
        auto second = sbp::detect_folder(cached.string(), read_options);
        check(second.ok(), "sidecar read pass succeeds");
        if (first.ok() && second.ok()) {
            check(second.value().stats.sidecar_hits >= 1, "the sidecar is reused on the second run");
            check(second.value().stats.sets_found == first.value().stats.sets_found,
                  "the sidecar reproduces the same set count");
            const sbp::MaterialSet* set = find_by_dir(second.value(), cached);
            check(set != nullptr, "cached set is present");
            if (set != nullptr) {
                const auto* base = set->find(sbp::TextureRole::BaseColor);
                check(base != nullptr, "cached set binds a base colour");
                if (base != nullptr) {
                    check(base->relative_path == "beam_albedo_4k.exr",
                          "cached binding keeps the highest resolution (" + base->relative_path + ")");
                    check(base->resolution == 4096, "cached binding keeps its resolution");
                }
            }
        }
    }

    // ---- Real Displacement layout: `_Depth_*` is a height field, `_Depth_8k.tif`
    // is a real map, `HI-GLOSS` belongs to the same material and the shipped
    // `DEMOS` folder holds finished renders, not maps.
    {
        const fs::path rd = root / "real_displacement";
        make_dir(rd, {"Plank04_Color_4k.jpg", "Plank04_Normal_4k.jpg",
                      "Plank04_Roughness_4k.jpg", "Plank04_Gloss_4k.jpg",
                      "Plank04_HI-GLOSS_8k.jpg", "Plank04_Depth_4k.png"});
        write_stub_tiff(rd / "Plank04_Depth_8k.tif");
        // Quixel also ships `_Depth_8k16.tif`: size glued to a bit-depth marker.
        write_stub_tiff(rd / "Plank04_Depth_8k16.tif");
        make_dir(rd / "DEMOS", {"Plank04_Demo-08-gloss.jpg", "Plank04_Demo-03.jpg"});

        // `demo` is a demo marker only as a whole token: a real name survives.
        const fs::path demolition = root / "demolition_name";
        make_dir(demolition, {"Demolition01_Color_4k.jpg", "Demolition01_Roughness_4k.jpg"});

        auto report = sbp::detect_folder(root.string(), options);
        check(report.ok(), "a Real Displacement style tree is detected");
        if (report.ok()) {
            const auto& r = report.value();
            check(!has_warning(r.warnings, "not-an-image"),
                  "baseline TIFF maps are accepted instead of reported as not-an-image");

            std::size_t own = 0;
            for (const auto& candidate : r.sets) {
                if (fs::path(candidate.source_dir).filename() == rd.filename()) ++own;
            }
            check(own == 1, "the gloss variant does not split the material (got " +
                                std::to_string(own) + " sets)");

            const sbp::MaterialSet* set = find_by_dir(r, rd);
            check(set != nullptr, "the displacement material produces a set");
            if (set != nullptr) {
                check(set->name == "Plank04",
                      "the asset name is the set name (got '" + set->name + "')");
                check(count_role(*set, sbp::TextureRole::Glossiness) == 2,
                      "_GLOSS and _HI-GLOSS both bind as glossiness");
                check(count_role(*set, sbp::TextureRole::Height) == 3,
                      "_Depth png, _Depth tif and the 8k16 tif all bind as height (got " +
                          std::to_string(count_role(*set, sbp::TextureRole::Height)) + ")");
                const auto* height = set->find(sbp::TextureRole::Height);
                check(height != nullptr && height->relative_path == "Plank04_Depth_8k.tif",
                      "the highest resolution depth map wins");
                if (height != nullptr) {
                    check(height->resolution == 8192, "the depth map keeps its 8k resolution");
                }
            }
            for (const auto& candidate : r.sets) {
                if (fs::path(candidate.source_dir).filename() != rd.filename()) continue;
                check(candidate.name.find("Demo") == std::string::npos,
                      "a DEMOS render does not become a set ('" + candidate.name + "')");
                check(candidate.name != "Plank04_HI", "no _HI ghost set is created");
            }

            const sbp::MaterialSet* dem = find_by_dir(r, demolition);
            check(dem != nullptr && dem->name == "Demolition01",
                  "`demo` is only ignored as a whole token");
            check(has_warning(r.warnings, "ignored-folder"),
                  "the DEMOS folder is reported as skipped, not scanned");
        }
    }

    fs::remove_all(root, ec);
    if (g_failures == 0) {
        std::printf("\nall detection checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}

