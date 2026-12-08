// SPDX-License-Identifier: MIT
//
// Focused tests for the vendor-neutral texture-name matcher. Everything here is
// pure string work, so these cases can afford to be exhaustive: each naming
// style an asset library ships gets one representative, plus the negative cases
// that a substring matcher would get wrong.
#include <clocale>
#include <cstdio>
#include <string>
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

bool same_role(sbp::TextureRole actual, sbp::TextureRole expected) { return actual == expected; }

void expect_role(const char* filename, sbp::TextureRole role) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.matched, std::string("matches: ") + filename);
    check(same_role(m.role, role),
          std::string("role of ") + filename + " is " + sbp::to_string(role) + " (got " +
              sbp::to_string(m.role) + ")");
}

void expect_leftover(const char* filename, const std::string& expected) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.matched, std::string("matches: ") + filename);
    check(m.leftover == expected, std::string("leftover of ") + filename + " is '" + expected +
                                      "' (got '" + m.leftover + "')");
}

void expect_resolution(const char* filename, int pixels) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(m.resolution == pixels, std::string("resolution of ") + filename + " is " +
                                      std::to_string(pixels) + " (got " +
                                      std::to_string(m.resolution) + ")");
}

void expect_unmatched(const char* filename) {
    const sbp::NameMatch m = sbp::match_texture_name(filename);
    check(!m.matched, std::string("does not match: ") + filename);
}

/// Naming styles are cosmetic: they must not change the answer.
void test_naming_styles() {
    expect_role("wood_basecolor.png", sbp::TextureRole::BaseColor);
    expect_role("wood_BaseColor.png", sbp::TextureRole::BaseColor);
    expect_role("wood-base-color.png", sbp::TextureRole::BaseColor);
    expect_role("wood base color.png", sbp::TextureRole::BaseColor);
    expect_role("woodBaseColor.png", sbp::TextureRole::BaseColor);
    expect_role("WOOD_BASECOLOR.PNG", sbp::TextureRole::BaseColor);
    expect_role("T_Rock_Moss_BC_4K.png", sbp::TextureRole::BaseColor);
    expect_role("brick_2k_basecolor.jpg", sbp::TextureRole::BaseColor);
    expect_role("material_albedo_v2.tif", sbp::TextureRole::BaseColor);
    expect_role("wood.diffuse.4096.png", sbp::TextureRole::BaseColor);

    expect_role("wood_Normal.png", sbp::TextureRole::Normal);
    expect_role("T_Rock_Moss_N_4K.png", sbp::TextureRole::Normal);
    expect_role("wood_nrm_2k.exr", sbp::TextureRole::Normal);
    expect_role("wood.Mtl.Normal.DX.png", sbp::TextureRole::Normal);

    expect_role("T_Rock_Moss_R_4K.png", sbp::TextureRole::Roughness);
    expect_role("T_Rock_Moss_M_4K.png", sbp::TextureRole::Metallic);
    expect_role("T_Rock_Moss_H_4K.png", sbp::TextureRole::Height);
}

/// Whole-token boundaries: `diffraction` is not a diffuse map.
void test_token_boundaries() {
    expect_unmatched("wood_diffraction.png");
    expect_unmatched("normalize_settings.png");
    expect_unmatched("metallicware.png");
    expect_unmatched("roughnessless.png");
    expect_unmatched("preview_wood.png");

    // A word may sit next to a separator and still match.
    expect_role("diffraction_wood_diff.png", sbp::TextureRole::BaseColor);
}

/// When two keywords both match, the one that ends later wins; at equal end the
/// longer one wins. This is what keeps `coat_roughness` off the Roughness slot.
void test_endmost_wins() {
    expect_role("wood_sheen_roughness.png", sbp::TextureRole::Sheen);
    expect_role("wood_coat_roughness.png", sbp::TextureRole::ClearcoatRoughness);
    expect_role("wood_clearcoat_normal.png", sbp::TextureRole::Normal);
    expect_role("wood_coat_color.png", sbp::TextureRole::Clearcoat);

    const sbp::NameMatch m = sbp::match_texture_name("wood_sheen_roughness.png");
    check(m.keyword == "sheenroughness", "longest keyword wins at the same end (" + m.keyword + ")");
}

/// Pad includes a normal map that is not a `normal` token.
void test_normal_convention() {
    const sbp::NameMatch gl = sbp::match_texture_name("stone_nor_gl_1k.png");
    check(same_role(gl.role, sbp::TextureRole::Normal), "opengl normal recognised");
    check(gl.convention == "opengl", "gl convention recorded (" + gl.convention + ")");

    const sbp::NameMatch dx = sbp::match_texture_name("stone_NormalDX_1k.png");
    check(same_role(dx.role, sbp::TextureRole::Normal), "directx normal recognised");
    check(dx.convention == "directx", "dx convention recorded (" + dx.convention + ")");

    const sbp::NameMatch plain = sbp::match_texture_name("stone_normal_1k.png");
    check(plain.convention.empty(), "plain normal has no convention");
}

/// Packed composite maps.
void test_packed_maps() {
    for (const char* name : {"wood_ARM_1k.jpg", "wood_orm_2k.png", "T_Rock_ORM_4K.png"}) {
        const sbp::NameMatch m = sbp::match_texture_name(name);
        check(m.matched, std::string("packed map matches: ") + name);
        check(m.is_packed(), std::string("packed map is packed: ") + name);
        check(m.packed.size() == 3, std::string("packed map yields three channels: ") + name);
        if (m.packed.size() == 3) {
            check(m.packed[0].role == sbp::TextureRole::AmbientOcclusion && m.packed[0].mask == 0x1,
                  std::string("R is AO: ") + name);
            check(m.packed[1].role == sbp::TextureRole::Roughness && m.packed[1].mask == 0x2,
                  std::string("G is roughness: ") + name);
            check(m.packed[2].role == sbp::TextureRole::Metallic && m.packed[2].mask == 0x4,
                  std::string("B is metallic: ") + name);
        }
    }

    const sbp::NameMatch rma = sbp::match_texture_name("wood_rma_1k.png");
    check(rma.is_packed(), "rma is a packed map");
    if (rma.is_packed()) {
        check(rma.packed[0].role == sbp::TextureRole::Roughness, "rma R is roughness");
        check(rma.packed[2].role == sbp::TextureRole::AmbientOcclusion, "rma B is AO");
    }
}

/// Resolution tokens in every spelling, and the same set at different sizes.
void test_resolution_tokens() {
    expect_resolution("wood_diff_1k.png", 1024);
    expect_resolution("wood_diff_2k.png", 2048);
    expect_resolution("wood_diff_4k.png", 4096);
    expect_resolution("wood_diff_8k.png", 8192);
    expect_resolution("wood_diff_16k.png", 16384);
    expect_resolution("wood_diff_512.png", 512);
    expect_resolution("wood_diff_1024.png", 1024);
    expect_resolution("wood_diff_2048.png", 2048);
    expect_resolution("wood_diff_4096.png", 4096);
    expect_resolution("wood_diff_8192.png", 8192);
    expect_resolution("wood_diff_1024px.png", 1024);
    expect_resolution("wood_diff_2048PX.png", 2048);
    expect_resolution("wood_2k_basecolor.png", 2048);
    expect_resolution("wood_basecolor.png", 0);

    // The token must be dropped from the derived name, or every size would look
    // like a different material.
    expect_leftover("brick_2k_basecolor.png", "brick");
    expect_leftover("plank_flooring_04_diff_1k.jpg", "plank_flooring_04");
    expect_leftover("T_Rock_Moss_BC_4K.png", "T_Rock_Moss");
}

/// UDIM tiles are not resolutions and not separate materials.
void test_udim() {
    const sbp::NameMatch m = sbp::match_texture_name("wood_diffuse_1001.png");
    check(m.matched, "udim map matches");
    check(m.udim == "1001", "udim tile recorded (" + m.udim + ")");
    check(m.resolution == 0, "udim tile is not a resolution");
    check(m.leftover == "wood", "udim tile dropped from the name (" + m.leftover + ")");
}

/// Container format decides which file wins when a role exists in several.
void test_format_priority() {
    check(sbp::format_priority(".exr") > sbp::format_priority(".tif"), "exr beats tif");
    check(sbp::format_priority(".tif") > sbp::format_priority(".png"), "tif beats png");
    check(sbp::format_priority(".png") > sbp::format_priority(".tga"), "png beats tga");
    check(sbp::format_priority(".tga") > sbp::format_priority(".jpg"), "tga beats jpg");
    check(sbp::format_priority(".jpg") > sbp::format_priority(".bmp"), "jpg beats bmp");
    check(sbp::format_priority(".EXR") == sbp::format_priority(".exr"), "extension case insensitive");
    check(sbp::format_priority(".xyz") == 0, "unknown extension has no priority");

    const sbp::NameMatch m = sbp::match_texture_name("wood_diffuse.EXR");
    check(m.format_priority == 100, "format priority recorded on the match");
}

/// Chinese map names, used by plenty of domestic asset packs.
void test_cjk_names() {
    expect_role("wood_基础色.png", sbp::TextureRole::BaseColor);
    expect_role("wood_法线.png", sbp::TextureRole::Normal);
    expect_role("wood_粗糙度.png", sbp::TextureRole::Roughness);
    expect_role("wood_金属度.png", sbp::TextureRole::Metallic);
    expect_role("wood_高度.png", sbp::TextureRole::Height);
    expect_role("wood_自发光.png", sbp::TextureRole::Emissive);
    expect_leftover("wood_基础色_2k.png", "wood");
}

/// The matcher must never be surprised by odd input.
void test_edge_cases() {
    expect_unmatched("");
    expect_unmatched(".png");
    expect_unmatched("____.png");
    expect_unmatched("4k.png");

    const sbp::NameMatch no_ext = sbp::match_texture_name("wood_diffuse");
    check(no_ext.matched && no_ext.role == sbp::TextureRole::BaseColor,
          "an extension is optional");

    const sbp::NameMatch dotted = sbp::match_texture_name("my.material.v2.diffuse.png");
    check(dotted.matched, "dotted stems still match");
    check(dotted.leftover == "my_material_v2", "dotted stem keeps the asset name (" + dotted.leftover + ")");

    // A keyword that is the whole name leaves nothing behind; callers fall back
    // to the directory name in that case.
    const sbp::NameMatch bare = sbp::match_texture_name("albedo.png");
    check(bare.matched && bare.leftover.empty(), "bare keyword leaves no leftover");

    // Substring inside a longer unseparated word must not match.
    expect_unmatched("albedometer.png");
}

}  // namespace

int main() {
    // Deterministic formatting and case handling regardless of the host locale.
    std::setlocale(LC_ALL, "C");

    std::printf("keyword table entries: %zu\n", sbp::keyword_count());

    test_naming_styles();
    test_token_boundaries();
    test_endmost_wins();
    test_normal_convention();
    test_packed_maps();
    test_resolution_tokens();
    test_udim();
    test_format_priority();
    test_cjk_names();
    test_edge_cases();

    if (g_failures == 0) {
        std::printf("PASS: %d check(s)\n", g_checks);
        return 0;
    }
    std::printf("FAIL: %d failure(s) out of %d check(s)\n", g_failures, g_checks);
    return 1;
}
