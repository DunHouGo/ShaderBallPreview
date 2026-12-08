// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "sbp/pbr/material.hpp"

namespace sbp {

/// One channel of a packed map (`ARM`, `ORM`, `RMA`): `mask` is 1=R 2=G 4=B 8=A.
struct PackedChannel {
    std::uint32_t mask = 0xF;
    TextureRole role = TextureRole::Unknown;
};

/// Outcome of matching a single filename against the keyword table.
///
/// The matcher is deliberately vendor-agnostic: one flat keyword table, applied
/// to every name regardless of who published the texture set. Vendor dialects
/// (`polyhaven`/`gsg`/`fab` …) are naming *styles*, not different grammars, so
/// gating rules by profile only ever cost recall.
///
/// Matching follows the whole-token rule used by mature asset pipelines: a
/// keyword only counts when it occupies complete tokens after normalisation, so
/// `wood_diffuse_1k` hits `diffuse` but `wood_diffraction` does not. When
/// several keywords hit, the one ending furthest into the name wins (`coat_normal`
/// beats `normal`), and at equal end offsets the longer keyword wins.
struct NameMatch {
    TextureRole role = TextureRole::Unknown;
    std::uint32_t channel_mask = 0xF;   // 0xF for a dedicated map
    std::vector<PackedChannel> packed;  // non-empty for ARM/ORM/RMA style maps
    std::string keyword;                // keyword that won, as registered
    std::string convention;             // "directx" / "opengl" for normal maps, else empty
    float specificity = 1.0f;           // 1.0 precise keyword, < 1.0 generic one
    int resolution = 0;                 // pixels decoded from `_1k` / `_2048`; 0 when absent
    std::string udim;                   // `1001` when the name carries a UDIM tile index
    int format_priority = 0;            // see format_priority()
    std::string leftover;               // basename with matched/ignorable tokens removed
    bool matched = false;

    [[nodiscard]] bool is_packed() const { return !packed.empty(); }
};

/// Lowercase alnum-only projection used for boundary-safe keyword search.
struct NormalizedName {
    std::string text;             // alnum characters, lowercased
    std::vector<bool> boundary;   // boundary[i]: text[i] begins a token
    std::vector<std::size_t> origin;  // origin[i]: index of text[i] in the input
};

/// Collapse a name into the form the matcher works on: separators, case and CJK
/// punctuation all disappear, while token starts are remembered so `a_b` and
/// `aB` both delimit keywords exactly like `a b`.
[[nodiscard]] NormalizedName normalize_name(std::string_view stem);

/// Pixel size encoded by a resolution token (`1k` → 1024, `2048px` → 2048, …).
/// Returns 0 when the token is not a resolution — that is the only test callers
/// need, so there is no separate predicate.
[[nodiscard]] int resolution_of_token(std::string_view token);

/// Preference between two files that could serve the same channel. Higher wins,
/// following the usual authoring order: EXR (lossless, 32/16-bit) over TIFF, PNG,
/// TGA, JPEG, BMP. 0 means "not a texture format we rank".
[[nodiscard]] int format_priority(std::string_view extension);

/// Split a packed specification such as `R=AmbientOcclusion,G=Roughness,B=Metallic`.
[[nodiscard]] std::vector<PackedChannel> parse_packed_channels(std::string_view spec);

/// Classify one filename. Only the stem is inspected for keywords; the extension
/// contributes format priority.
[[nodiscard]] NameMatch match_texture_name(std::string_view filename);

/// Numbers of keywords in the built-in table (for tests and `--json` diagnostics).
[[nodiscard]] std::size_t keyword_count();

}  // namespace sbp
