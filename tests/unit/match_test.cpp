// SPDX-License-Identifier: MIT
//
// Exhaustive tests for the vendor-neutral texture-name matcher.
//
// Everything here is pure string work, so the cases can afford to be thorough:
// every naming style an asset library ships gets representatives, every channel
// alias gets one, and the near-miss words are listed explicitly because they are
// exactly what a substring matcher gets wrong. The matcher has no I/O and no
// globals, so a failure points at one keyword or one rule.
#include <cmath>
#include <clocale>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "sbp/core/result.hpp"
#include "sbp/pbr/material.hpp"
#include "sbp/pbr/name_match.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& what) {
    ++g_checks;
    if (condition) return;
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
}

std::string role_name(sbp::TextureRole role) { return sbp::to_string(role); }

void expect_role(std::string_view filename, sbp::TextureRole role) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.matched, "matches: " + std::string(filename));
    check(m.role == role, "role of " + std::string(filename) + " is " + role_name(role) + " (got " +
                              role_name(m.role) + ")");
}

void expect_keyword(std::string_view filename, std::string_view keyword) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.matched, "matches: " + std::string(filename));
    check(m.keyword == keyword, "keyword of " + std::string(filename) + " is '" +
                                    std::string(keyword) + "' (got '" + m.keyword + "')");
}

void expect_leftover(std::string_view filename, std::string_view expected) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.matched, "matches: " + std::string(filename));
    check(m.leftover == expected, "leftover of " + std::string(filename) + " is '" +
                                      std::string(expected) + "' (got '" + m.leftover + "')");
}

void expect_resolution(std::string_view filename, int pixels) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.resolution == pixels, "resolution of " + std::string(filename) + " is " +
                                      std::to_string(pixels) + " (got " +
                                      std::to_string(m.resolution) + ")");
}

void expect_convention(std::string_view filename, std::string_view convention) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.convention == convention, "convention of " + std::string(filename) + " is '" +
                                          std::string(convention) + "' (got '" + m.convention + "')");
}

void expect_unmatched(std::string_view filename) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(!m.matched, "does not match: " + std::string(filename));
}

void expect_specificity(std::string_view filename, float expected) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    const bool close = std::fabs(m.specificity - expected) < 1e-4f;
    check(close, "specificity of " + std::string(filename) + " is " + std::to_string(expected) +
                     " (got " + std::to_string(m.specificity) + ")");
}

// ---------------------------------------------------------------------------
// table shape
// ---------------------------------------------------------------------------

/// A stalled table (someone deleting keywords during a refactor) should be loud.
void test_table_shape() {
    const std::size_t count = sbp::keyword_count();
    check(count >= 180, "keyword table has at least 180 entries (got " + std::to_string(count) + ")");
    check(count <= 400, "keyword table stays reviewable, under 400 entries (got " +
                            std::to_string(count) + ")");
}

// ---------------------------------------------------------------------------
// naming styles: cosmetic differences must not change the answer
// ---------------------------------------------------------------------------

void test_naming_styles() {
    struct Case {
        const char* filename;
        sbp::TextureRole role;
    };
    const Case cases[] = {
        // lowercase with underscore separators
        {"wood_basecolor.png", sbp::TextureRole::BaseColor},
        {"wood_base_color.png", sbp::TextureRole::BaseColor},
        {"wood_nor.png", sbp::TextureRole::Normal},
        {"wood_nrml.png", sbp::TextureRole::Normal},

        // PascalCase (Substance / GSG)
        {"Concrete_Wall_BaseColor.png", sbp::TextureRole::BaseColor},
        {"Concrete_Wall_Roughness.png", sbp::TextureRole::Roughness},
        {"Concrete_Wall_Normal.png", sbp::TextureRole::Normal},
        {"WoodPlanksAO.png", sbp::TextureRole::AmbientOcclusion},
        {"MetalGridEmissive.tif", sbp::TextureRole::Emissive},

        // kebab case (marketplace style)
        {"wood-base-color.png", sbp::TextureRole::BaseColor},
        {"wood-basecolor-2K.jpg", sbp::TextureRole::BaseColor},
        {"brick-wall-02-ao-2K.png", sbp::TextureRole::AmbientOcclusion},

        // spaces
        {"wood base color.png", sbp::TextureRole::BaseColor},
        {"wood height 16bit.exr", sbp::TextureRole::Height},

        // dots as separators
        {"wood.diffuse.4096.png", sbp::TextureRole::BaseColor},
        {"wood.mtl.normal.dx.png", sbp::TextureRole::Normal},

        // UE single-letter codes
        {"T_Rock_Moss_BC_4K.png", sbp::TextureRole::BaseColor},
        {"T_Rock_Moss_N_4K.png", sbp::TextureRole::Normal},
        {"T_Rock_Moss_R_4K.png", sbp::TextureRole::Roughness},
        {"T_Rock_Moss_M_4K.png", sbp::TextureRole::Metallic},
        {"T_Rock_Moss_H_4K.png", sbp::TextureRole::Height},
        {"T_Rock_Moss_ORM_4K.png", sbp::TextureRole::Roughness},

        // <asset>_<map>_<res> (Poly Haven / ambientCG)
        {"plank_04_diff_1k.jpg", sbp::TextureRole::BaseColor},
        {"plank_04_rough_1k.exr", sbp::TextureRole::Roughness},
        {"plank_04_nor_gl_1k.jpg", sbp::TextureRole::Normal},
        {"plank_04_disp_1k.png", sbp::TextureRole::Height},
        {"plank_04_arm_1k.jpg", sbp::TextureRole::Roughness},

        // upper case extension, mixed separators
        {"Rock-Wall_Diffuse.2K.EXR", sbp::TextureRole::BaseColor},
        {"Rock_Wall-roughness.png", sbp::TextureRole::Roughness},

        // vendored shorthands
        {"wood_bc.png", sbp::TextureRole::BaseColor},
        {"wood_alb.png", sbp::TextureRole::Unknown},  // `alb` is not the `albedo` token
        {"wood_albedo.png", sbp::TextureRole::BaseColor},
        {"wood_f0.png", sbp::TextureRole::Metallic},
        {"wood_mtl.png", sbp::TextureRole::Metallic},
        {"wood_rgh.png", sbp::TextureRole::Roughness},
        {"wood_gls.png", sbp::TextureRole::Glossiness},
        {"wood_hgt.png", sbp::TextureRole::Height},
        {"wood_cavity.png", sbp::TextureRole::AmbientOcclusion},
        {"wood_cutout.png", sbp::TextureRole::Opacity},
        {"wood_sss.png", sbp::TextureRole::Subsurface},
        {"wood_aniso.png", sbp::TextureRole::Anisotropy},
        {"wood_ior.png", sbp::TextureRole::Ior},

        // Real Displacement libraries: `_Depth_*` is a height field, and the
        // `HiGloss` / `HI-GLOSS` variant belongs to the same material.
        {"Rock_Depth_4k.png", sbp::TextureRole::Height},
        {"rock_depth_8k.tif", sbp::TextureRole::Height},
        {"BRICK-WALL-04_HiGloss_4k.jpg", sbp::TextureRole::Glossiness},
        {"ForestFloor-01_HI-GLOSS_4k.jpg", sbp::TextureRole::Glossiness},
        {"wood_HIGLOSS_2k.jpg", sbp::TextureRole::Glossiness},
        // `8k16` is the 8k size plus a 16-bit marker, not a size of its own.
        {"SOIL-06-BARK-MULCH_270cm_Depth_8k16.tif", sbp::TextureRole::Height},
        {"wood_4k32_Normal.png", sbp::TextureRole::Normal},
    };
    for (const Case& c : cases) {
        if (c.role == sbp::TextureRole::Unknown) {
            expect_unmatched(c.filename);
        } else {
            expect_role(c.filename, c.role);
        }
    }
}

// ---------------------------------------------------------------------------
// whole-token boundaries
// ---------------------------------------------------------------------------

void test_token_boundaries() {
    // Near misses: a substring matcher would call all of these maps.
    expect_unmatched("wood_diffraction.png");
    expect_unmatched("normalize_settings.png");
    expect_unmatched("metallicware.png");
    expect_unmatched("roughnessless.png");
    expect_unmatched("albedometer.png");
    expect_unmatched("colourize.png");
    expect_unmatched("speculation.png");
    expect_unmatched("heighten.png");
    expect_unmatched("opaque.png");
    expect_unmatched("nothing_here.png");
    expect_unmatched("preview_wood.png");  // our own render output, not a map

    // A real word may sit beside a near miss.
    expect_role("diffraction_wood_diff.png", sbp::TextureRole::BaseColor);
    expect_role("preview_diffuse.png", sbp::TextureRole::BaseColor);

    // Any separator counts as a boundary: dash, dot, space, parenthesis, bracket.
    expect_role("wood-diff.png", sbp::TextureRole::BaseColor);
    expect_role("wood.diff.png", sbp::TextureRole::BaseColor);
    expect_role("wood diff.png", sbp::TextureRole::BaseColor);
    expect_role("wood(diff).png", sbp::TextureRole::BaseColor);
    expect_role("[wood]_roughness.png", sbp::TextureRole::Roughness);

    // camelCase transitions are boundaries too.
    expect_role("woodDiffuse.png", sbp::TextureRole::BaseColor);
    expect_role("woodRoughnessMap.png", sbp::TextureRole::Roughness);
}

// ---------------------------------------------------------------------------
// endmost wins, then longest
// ---------------------------------------------------------------------------

void test_endmost_wins() {
    expect_role("wood_sheen_roughness.png", sbp::TextureRole::Sheen);
    expect_keyword("wood_sheen_roughness.png", "sheenroughness");

    expect_role("wood_coat_roughness.png", sbp::TextureRole::ClearcoatRoughness);
    expect_keyword("wood_coat_roughness.png", "coatroughness");

    expect_role("wood_sheen_color.png", sbp::TextureRole::Sheen);
    expect_keyword("wood_sheen_color.png", "sheencolor");

    expect_role("wood_coat_color.png", sbp::TextureRole::Clearcoat);
    expect_keyword("wood_coat_color.png", "coatcolor");

    expect_role("wood_clearcoat_normal.png", sbp::TextureRole::Normal);
    expect_keyword("wood_clearcoat_normal.png", "normal");

    expect_role("wood_anisotropy_angle.png", sbp::TextureRole::Anisotropy);
    expect_keyword("wood_anisotropy_angle.png", "anisotropyangle");

    // Two independent maps in one name: the later word wins, and the earlier one
    // becomes part of the derived name (it is not dropped).
    expect_role("wood_basecolor_height.png", sbp::TextureRole::Height);
    expect_leftover("wood_basecolor_height.png", "wood_basecolor");

    // Same end, longer keyword wins: `basecolor` beats `color`.
    expect_keyword("wood_base_color.png", "basecolor");
    // ... and `diffusemap` beats `diffuse`.
    expect_keyword("wood_diffusemap.png", "diffusemap");
}

// ---------------------------------------------------------------------------
// trailing single-letter codes
// ---------------------------------------------------------------------------

void test_trailing_codes() {
    expect_role("T_Rock_Moss_N_4K.png", sbp::TextureRole::Normal);
    expect_role("T_Rock_Moss_R_4K.png", sbp::TextureRole::Roughness);
    expect_role("T_Rock_Moss_M_4K.png", sbp::TextureRole::Metallic);
    expect_role("T_Rock_Moss_H_4K.png", sbp::TextureRole::Height);

    // A resolution or UDIM suffix may follow the code.
    expect_role("T_Rock_Moss_N_2k.png", sbp::TextureRole::Normal);
    expect_role("T_Rock_Moss_N_1024.png", sbp::TextureRole::Normal);
    expect_role("T_Rock_Moss_N_1001.png", sbp::TextureRole::Normal);

    // A single letter that is not at the tail is not a code: the real word wins.
    expect_role("n_wood_albedo.png", sbp::TextureRole::BaseColor);
    expect_role("wood_r_diffuse.png", sbp::TextureRole::BaseColor);
    // ... and a lone letter followed by a word is not a map at all.
    expect_unmatched("n_wood.png");
    expect_unmatched("r_wall.png");
}

// ---------------------------------------------------------------------------
// tangent-space convention
// ---------------------------------------------------------------------------

void test_normal_convention() {
    for (const char* name : {"stone_nor_gl_1k.png", "stone_norgl_1k.png", "stone_normalgl.png",
                             "stone_nrm_gl_2k.exr", "stone_NormalGL_4K.png"}) {
        expect_role(name, sbp::TextureRole::Normal);
        expect_convention(name, "opengl");
    }
    for (const char* name : {"stone_NormalDX_1k.png", "stone_nor_dx_1k.png", "stone_nrmdx.png",
                             "stone_normaldirectx.tif", "stone_normalsDX.png"}) {
        expect_role(name, sbp::TextureRole::Normal);
        expect_convention(name, "directx");
    }

    // A plain normal map carries no convention; the renderer then assumes OpenGL.
    expect_convention("stone_normal_1k.png", "");
    expect_convention("stone_nrm.png", "");
    expect_convention("stone_normals.png", "");

    // The convention must survive the resolution suffix, since the renderer keys
    // the green-channel flip off the keyword that matched.
    expect_keyword("stone_nor_dx_4k.jpg", "nordx");
    expect_resolution("stone_nor_dx_4k.jpg", 4096);
    expect_leftover("stone_nor_dx_4k.jpg", "stone");
}

// ---------------------------------------------------------------------------
// packed composite maps
// ---------------------------------------------------------------------------

void check_packed(std::string_view filename, std::uint32_t r, std::uint32_t g, std::uint32_t b) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.matched, "packed map matches: " + std::string(filename));
    check(m.is_packed(), "is packed: " + std::string(filename));
    if (!m.is_packed()) return;
    check(m.packed.size() == 3, "three channels: " + std::string(filename));
    if (m.packed.size() != 3) return;
    check(m.packed[0].mask == 0x1, "first channel is R: " + std::string(filename));
    check(m.packed[1].mask == 0x2, "second channel is G: " + std::string(filename));
    check(m.packed[2].mask == 0x4, "third channel is B: " + std::string(filename));
    check(static_cast<std::uint32_t>(m.packed[0].role) == r, "R slot: " + std::string(filename));
    check(static_cast<std::uint32_t>(m.packed[1].role) == g, "G slot: " + std::string(filename));
    check(static_cast<std::uint32_t>(m.packed[2].role) == b, "B slot: " + std::string(filename));
}

void test_packed_maps() {
    const std::uint32_t ao = static_cast<std::uint32_t>(sbp::TextureRole::AmbientOcclusion);
    const std::uint32_t rough = static_cast<std::uint32_t>(sbp::TextureRole::Roughness);
    const std::uint32_t metal = static_cast<std::uint32_t>(sbp::TextureRole::Metallic);

    // arm / orm: R=AO, G=Roughness, B=Metallic
    for (const char* name : {"wood_ARM_1k.jpg", "wood_orm_2k.png", "T_Rock_ORM_4K.png",
                             "wood_ao_roughness_metal.png", "wood_ao_roughness_metallic.tif",
                             "wood_occlusion_roughness_metallic.png"}) {
        check_packed(name, ao, rough, metal);
        expect_specificity(name, 0.95f);
    }

    // rma: R=Roughness, G=Metallic, B=AO
    check_packed("wood_rma_1k.png", rough, metal, ao);
    expect_specificity("wood_rma_1k.png", 0.92f);

    // mrao: R=Metallic, G=Roughness, B=AO
    check_packed("wood_mrao_1k.png", metal, rough, ao);
    expect_specificity("wood_mrao_1k.png", 0.9f);

    // The packed token is part of the map name, so it leaves the derived name.
    expect_leftover("plank_04_arm_1k.jpg", "plank_04");
    expect_leftover("T_Rock_Moss_ORM_4K.png", "T_Rock_Moss");

    // A packed map is not a normal map, a height map or a base colour.
    const sbp::NameMatch m = sbp::match_texture_name("wood_arm.png");
    check(m.role == sbp::TextureRole::Roughness, "packed map's primary role is roughness");
    check(m.channel_mask != 0xF, "packed map narrows the channel mask");

    // Words that merely start with the letters do not pack.
    expect_unmatched("armchair.png");
    expect_unmatched("ormolu.png");
}

// ---------------------------------------------------------------------------
// resolution tokens
// ---------------------------------------------------------------------------

void test_resolution_tokens() {
    // k-suffixes at the tail
    expect_resolution("wood_diff_1k.png", 1024);
    expect_resolution("wood_diff_2k.png", 2048);
    expect_resolution("wood_diff_4k.png", 4096);
    expect_resolution("wood_diff_8k.png", 8192);
    expect_resolution("wood_diff_16k.png", 16384);

    // explicit pixel counts
    expect_resolution("wood_diff_512.png", 512);
    expect_resolution("wood_diff_1024.png", 1024);
    expect_resolution("wood_diff_2048.png", 2048);
    expect_resolution("wood_diff_4096.png", 4096);
    expect_resolution("wood_diff_8192.png", 8192);

    // `px` suffix, any case
    expect_resolution("wood_diff_1024px.png", 1024);
    expect_resolution("wood_diff_2048PX.png", 2048);
    expect_resolution("wood_diff_4K.png", 4096);
    expect_resolution("wood_diff_16K.png", 16384);

    // anywhere in the name, not just the tail
    expect_resolution("wood_2k_basecolor.png", 2048);
    expect_resolution("wood_1024_basecolor_roughness_2k.png", 2048);

    // glued to a camelCase word: BaseColor4K, Normal1001-style suffixes
    expect_resolution("wood_Diffuse4K.png", 4096);
    expect_role("wood_Diffuse4K.png", sbp::TextureRole::BaseColor);
    expect_leftover("wood_Diffuse4K.png", "wood");
    expect_resolution("WoodBaseColor2k.png", 2048);
    expect_role("WoodBaseColor2k.png", sbp::TextureRole::BaseColor);

    // not resolutions
    expect_resolution("wood_basecolor.png", 0);
    expect_resolution("wood_diff_24k.png", 0);   // not a standard size
    expect_resolution("wood_diff_3k.png", 0);
    expect_resolution("wood_02_variant.png", 0);  // short asset numbering
    expect_resolution("my.material.v2.diffuse.png", 0);

    // the token never survives into the derived name
    expect_leftover("brick_2k_basecolor.png", "brick");
    expect_leftover("plank_flooring_04_diff_1k.jpg", "plank_flooring_04");
    expect_leftover("T_Rock_Moss_BC_4K.png", "T_Rock_Moss");
    expect_leftover("wood_diffuse.1024.png", "wood");
}

void test_resolution_of_token() {
    check(sbp::resolution_of_token("1k") == 1024, "1k");
    check(sbp::resolution_of_token("2K") == 2048, "2K");
    check(sbp::resolution_of_token("4k") == 4096, "4k");
    check(sbp::resolution_of_token("16k") == 16384, "16k");
    check(sbp::resolution_of_token("512") == 512, "512");
    check(sbp::resolution_of_token("4096") == 4096, "4096");
    check(sbp::resolution_of_token("2048px") == 2048, "2048px");
    check(sbp::resolution_of_token("_2k_") == 2048, "surrounding separators ignored");
    check(sbp::resolution_of_token("32k") == 0, "32k is not a standard size");
    check(sbp::resolution_of_token("") == 0, "empty token");
    check(sbp::resolution_of_token("k") == 0, "bare k");
    check(sbp::resolution_of_token("diffuse") == 0, "a word is not a size");
    check(sbp::resolution_of_token("1001") == 0, "UDIM tile is not a resolution");
}

// ---------------------------------------------------------------------------
// UDIM tiles
// ---------------------------------------------------------------------------

void test_udim() {
    const sbp::NameMatch m = sbp::match_texture_name("wood_diffuse_1001.png");
    check(m.matched, "udim map matches");
    check(m.udim == "1001", "udim tile recorded (" + m.udim + ")");
    check(m.resolution == 0, "udim tile is not a resolution");
    check(m.leftover == "wood", "udim tile dropped from the name (" + m.leftover + ")");

    // Tiles of one atlas stay one material.
    for (const char* tile : {"1001", "1002", "1003", "1004", "1010"}) {
        const std::string name = std::string("wood_diffuse_") + tile + ".png";
        expect_leftover(name, "wood");
    }

    // UDIM and a size may coexist; both leave the name.
    const sbp::NameMatch both = sbp::match_texture_name("wood_diffuse_1001_4k.exr");
    check(both.udim == "1001" && both.resolution == 4096, "udim and resolution coexist");
    check(both.leftover == "wood", "both suffixes dropped (" + both.leftover + ")");
}

// ---------------------------------------------------------------------------
// container format priority
// ---------------------------------------------------------------------------

void test_format_priority() {
    // The full chain, high to low.
    const char* chain[] = {".exr", ".tif", ".hdr", ".png", ".tga", ".dds", ".jpg", ".bmp", ".ktx2"};
    for (std::size_t i = 0; i + 1 < std::size(chain); ++i) {
        const int hi = sbp::format_priority(chain[i]);
        const int lo = sbp::format_priority(chain[i + 1]);
        check(hi > lo, std::string("priority order ") + chain[i] + " > " + chain[i + 1]);
    }

    check(sbp::format_priority(".tiff") == sbp::format_priority(".tif"), "tiff == tif");
    check(sbp::format_priority(".jpeg") == sbp::format_priority(".jpg"), "jpeg == jpg");
    check(sbp::format_priority(".EXR") == 100, "extension case insensitive");
    check(sbp::format_priority(".XyZ") == 0, "unknown extension has no priority");
    check(sbp::format_priority("") == 0, "empty extension has no priority");
    check(sbp::format_priority(".exr") == 100, "exr is the preferred container");
    check(sbp::format_priority(".png") == 85, "png baseline");

    const sbp::NameMatch m = sbp::match_texture_name("wood_diffuse.EXR");
    check(m.format_priority == 100, "format priority recorded on the match");

    const sbp::NameMatch no_ext = sbp::match_texture_name("wood_diffuse");
    check(no_ext.format_priority == 0, "no extension means no priority");
    check(no_ext.matched, "an extension is optional");
}

// ---------------------------------------------------------------------------
// derived (leftover) names
// ---------------------------------------------------------------------------

void test_leftover() {
    // The matched word, size, UDIM and noise tokens leave; everything else stays,
    // in its original casing.
    expect_leftover("Concrete_Wall_BaseColor.png", "Concrete_Wall");
    expect_leftover("brick_wall_02-basecolor-2K.jpg", "brick_wall_02");
    expect_leftover("plank_flooring_04_nor_gl_1k.jpg", "plank_flooring_04");
    expect_leftover("Rock-Wall_Diffuse.2K.EXR", "Rock_Wall");  // separators normalize to `_`
    expect_leftover("woodDiffuse.png", "wood");

    // Noise words carry no identity.
    expect_leftover("wood_map_diffuse.png", "wood");
    expect_leftover("wood_diffuse_tex_dx.png", "wood");
    expect_leftover("wood_texture_diffuse_gl.png", "wood");
    expect_leftover("wood_diffuse_tga.png", "wood");
    // ... but a name that reads like a word is not noise.
    expect_leftover("maple_diffuse.png", "maple");
    expect_leftover("texel_roughness.png", "texel");

    // Dotted stems become underscore-joined names.
    expect_leftover("my.material.v2.diffuse.png", "my_material_v2");
    expect_leftover("wood.diffuse.4096.png", "wood");

    // A keyword that is the whole name leaves nothing; callers fall back to the
    // directory name in that case.
    const sbp::NameMatch bare = sbp::match_texture_name("albedo.png");
    check(bare.matched && bare.leftover.empty(), "bare keyword leaves no leftover");
    const sbp::NameMatch glued = sbp::match_texture_name("BaseColor4K.png");
    check(glued.matched && glued.leftover.empty(), "glued size suffix leaves no leftover");

    // Two-word keywords span both tokens.
    expect_leftover("wood_base_color.png", "wood");
    expect_leftover("wood_clear_coat_roughness.png", "wood");

    // The gloss variant must not leave a `hi` behind: `Hi-Gloss` and `HiGloss`
    // are the same material, so the derived name stays the asset name.
    expect_leftover("BRICK-WALL-04_HiGloss_4k.jpg", "BRICK_WALL_04");
    expect_leftover("ForestFloor-01_HI-GLOSS_8k.jpg", "Forest_Floor_01");
    expect_leftover("ForestFloor-01_GLOSS_8k.jpg", "Forest_Floor_01");

    // A glued bit depth belongs to the size it was glued onto: `8k16` must not
    // strand a `16` behind, or the material gains a one-map `_16` twin set.
    expect_leftover("SOIL-06-BARK-MULCH_270cm_Depth_8k16.tif", "SOIL_06_BARK_MULCH_270cm");
    expect_resolution("SOIL-06-BARK-MULCH_270cm_Depth_8k16.tif", 8192);
    expect_resolution("wood_4k32_Normal.png", 4096);
}

// ---------------------------------------------------------------------------
// Chinese map names
// ---------------------------------------------------------------------------

void test_cjk_names() {
    expect_role("wood_基础色.png", sbp::TextureRole::BaseColor);
    expect_role("wood_底色.png", sbp::TextureRole::BaseColor);
    expect_role("wood_漫反射.jpg", sbp::TextureRole::BaseColor);
    expect_role("wood_反射率.png", sbp::TextureRole::BaseColor);
    expect_role("wood_颜色贴图.png", sbp::TextureRole::BaseColor);
    expect_role("wood_颜色.png", sbp::TextureRole::BaseColor);
    expect_role("wood_法线.png", sbp::TextureRole::Normal);
    expect_role("wood_法线贴图.png", sbp::TextureRole::Normal);
    expect_role("wood_法线图.exr", sbp::TextureRole::Normal);
    expect_role("wood_粗糙度.png", sbp::TextureRole::Roughness);
    expect_role("wood_粗糙.png", sbp::TextureRole::Roughness);
    expect_role("wood_金属度.png", sbp::TextureRole::Metallic);
    expect_role("wood_金属性.png", sbp::TextureRole::Metallic);
    expect_role("wood_高度.png", sbp::TextureRole::Height);
    expect_role("wood_高度图.png", sbp::TextureRole::Height);
    expect_role("wood_置换.png", sbp::TextureRole::Height);
    expect_role("wood_凹凸.png", sbp::TextureRole::Height);
    expect_role("wood_环境光遮蔽.png", sbp::TextureRole::AmbientOcclusion);
    expect_role("wood_遮蔽.png", sbp::TextureRole::AmbientOcclusion);
    expect_role("wood_自发光.png", sbp::TextureRole::Emissive);
    expect_role("wood_发光.png", sbp::TextureRole::Emissive);
    expect_role("wood_透明度.png", sbp::TextureRole::Opacity);
    expect_role("wood_遮罩.png", sbp::TextureRole::Opacity);
    expect_role("wood_镜面.png", sbp::TextureRole::Specular);
    expect_role("wood_高光.png", sbp::TextureRole::Specular);
    expect_role("wood_光泽度.png", sbp::TextureRole::Glossiness);

    // Sizes and leftovers work the same way.
    expect_leftover("wood_基础色_2k.png", "wood");
    expect_resolution("木纹_基础色_1k.jpg", 1024);
    expect_leftover("木纹_基础色_1k.jpg", "木纹");
    expect_leftover("木纹_ARM_1k.jpg", "木纹");

    // Without a separator the CJK word is glued to its neighbour and must not
    // match: `wood基础色` is one token.
    expect_unmatched("wood基础色.png");
}

// ---------------------------------------------------------------------------
// specificity
// ---------------------------------------------------------------------------

void test_specificity() {
    expect_specificity("wood_basecolor.png", 1.0f);
    expect_specificity("wood_albedo.png", 1.0f);
    expect_specificity("wood_bc.png", 1.0f);
    expect_specificity("wood_color.png", 0.78f);   // ambiguous word
    expect_specificity("wood_met.png", 0.78f);
    expect_specificity("wood_spec.png", 0.8f);
    expect_specificity("wood_em.png", 0.75f);
    expect_specificity("wood_op.png", 0.75f);
    expect_specificity("wood_arm.png", 0.95f);
    expect_specificity("wood_rma.png", 0.92f);
    expect_specificity("wood_mrao.png", 0.9f);
    expect_specificity("wood_nor_gl.png", 1.0f);
    expect_specificity("T_Rock_Moss_N_4K.png", 0.7f);  // single letter
    expect_specificity("wood_颜色.png", 0.78f);
}

// ---------------------------------------------------------------------------
// normalization / tokenization
// ---------------------------------------------------------------------------

void test_normalize() {
    const sbp::NormalizedName camel = sbp::normalize_name("WoodBaseColor");
    check(camel.text == "woodbasecolor", "text is lowercased alnum (" + camel.text + ")");
    const std::size_t camel_tokens = [&] {
        std::size_t n = 0;
        for (bool b : camel.boundary) n += b ? 1u : 0u;
        return n;
    }();
    check(camel_tokens == 3, "camelCase yields three tokens (got " + std::to_string(camel_tokens) + ")");

    // `4K` stays one token even though K is upper case after a digit.
    const sbp::NormalizedName size = sbp::normalize_name("Diffuse4K");
    std::vector<std::string> parts;
    for (std::size_t i = 0; i < size.boundary.size(); ++i) {
        if (!size.boundary[i]) continue;
        std::size_t j = i + 1;
        while (j < size.boundary.size() && !size.boundary[j]) ++j;
        parts.emplace_back(size.text.substr(i, j - i));
        i = j - 1;
    }
    check(parts.size() == 2, "glued size suffix splits off (got " + std::to_string(parts.size()) + ")");
    if (parts.size() == 2) {
        check(parts[0] == "diffuse" && parts[1] == "4k", "tokens are diffuse|4k");
    }

    // `v2` is asset numbering, not a size, so it stays glued.
    const sbp::NormalizedName version = sbp::normalize_name("material.v2");
    check(version.text == "materialv2", "short numbering stays glued (" + version.text + ")");

    // Separators vanish but the origin map points back at the original bytes,
    // which is what keeps `Concrete_Wall` capitalized downstream.
    const sbp::NormalizedName spaced = sbp::normalize_name("Rock  Wall");
    check(spaced.text == "rockwall", "separators dropped (" + spaced.text + ")");
    check(spaced.origin.size() == spaced.text.size(), "origin map tracks every character");
    check(spaced.origin.front() == 0, "first character maps to index 0");
    check(spaced.origin.back() == 9, "last character maps past the separators (got " +
                                          std::to_string(spaced.origin.back()) + ")");

    // UTF-8 bytes survive normalization: they are name content, not separators.
    const sbp::NormalizedName cjk = sbp::normalize_name("木纹");
    check(cjk.text == "木纹", "UTF-8 bytes preserved (" + cjk.text + ")");
    check(cjk.boundary.size() == 6, "one boundary flag per byte (got " +
                                        std::to_string(cjk.boundary.size()) + ")");
}

void test_packed_channel_spec() {
    const std::uint32_t ao = static_cast<std::uint32_t>(sbp::TextureRole::AmbientOcclusion);
    const std::uint32_t rough = static_cast<std::uint32_t>(sbp::TextureRole::Roughness);

    const std::vector<sbp::PackedChannel> arm =
        sbp::parse_packed_channels("R=AmbientOcclusion,G=Roughness,B=Metallic");
    check(arm.size() == 3, "three channels parsed");
    if (arm.size() == 3) {
        check(arm[0].mask == 0x1 && static_cast<std::uint32_t>(arm[0].role) == ao, "R is AO");
        check(arm[1].mask == 0x2 && static_cast<std::uint32_t>(arm[1].role) == rough, "G is roughness");
    }

    // Unknown roles and malformed items are skipped rather than invented.
    check(sbp::parse_packed_channels("").empty(), "empty spec yields nothing");
    check(sbp::parse_packed_channels("R=Nonsense").empty(), "unknown role dropped");
    check(sbp::parse_packed_channels("AmbientOcclusion").empty(), "missing channel dropped");
    check(sbp::parse_packed_channels("X=AmbientOcclusion").empty(), "unknown channel dropped");
    check(sbp::parse_packed_channels("R=AmbientOcclusion").size() == 1, "single channel ok");
    check(sbp::parse_packed_channels("A=Opacity").size() == 1, "alpha channel ok");
}

// ---------------------------------------------------------------------------
// odd input
// ---------------------------------------------------------------------------

void test_edge_cases() {
    expect_unmatched("");
    expect_unmatched(".");
    expect_unmatched(".png");
    expect_unmatched("____.png");
    expect_unmatched("4k.png");
    expect_unmatched("1001.png");
    expect_unmatched("-- .png");

    // A path-like string is not how the matcher is called, but it must not crash
    // or match the directory name.
    expect_unmatched("textures/plank/");
    expect_role("textures/plank/diffuse.png", sbp::TextureRole::BaseColor);
    expect_leftover("textures/plank/diffuse.png", "textures_plank");

    // Very long names are fine; the scan is linear per keyword.
    std::string long_name(200, 'x');
    long_name += "_diffuse_4k.png";
    expect_role(long_name, sbp::TextureRole::BaseColor);
    expect_resolution(long_name, 4096);

    // Numbers inside an asset id do not become sizes.
    expect_leftover("chair_1800mm_roughness.png", "chair_1800mm");

    // A keyword appearing twice: the later one wins, the earlier stays in the name.
    expect_role("diffuse_albedo.png", sbp::TextureRole::BaseColor);
    expect_leftover("diffuse_albedo.png", "diffuse");
}

}  // namespace

int main() {
    // Unbuffered: if a case ever crashes, the last printed line names it.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // Deterministic formatting and case handling regardless of the host locale.
    std::setlocale(LC_ALL, "C");

    std::printf("keyword table entries: %zu\n", sbp::keyword_count());

    test_table_shape();
    test_naming_styles();
    test_token_boundaries();
    test_endmost_wins();
    test_trailing_codes();
    test_normal_convention();
    test_packed_maps();
    test_resolution_tokens();
    test_resolution_of_token();
    test_udim();
    test_format_priority();
    test_leftover();
    test_cjk_names();
    test_specificity();
    test_normalize();
    test_packed_channel_spec();
    test_edge_cases();

    if (g_failures == 0) {
        std::printf("PASS: %d check(s)\n", g_checks);
        return 0;
    }
    std::printf("FAIL: %d failure(s) out of %d check(s)\n", g_failures, g_checks);
    return 1;
}
