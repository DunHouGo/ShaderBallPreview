// SPDX-License-Identifier: MIT
#include "sbp/pbr/name_match.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace sbp {

namespace {

/// One keyword in the flat table.
///
/// `keyword` is the alnum-only lowercase form, so `base color`, `BaseColor` and
/// `base-colour` all collapse onto `basecolor`. `packed` carries the channel
/// layout for composite maps. `convention` records the tangent-space handness
/// implied by the token (`normal_dx` → OpenGL-vs-DirectX flip).
struct KeywordSpec {
    const char* keyword;
    TextureRole role;
    const char* packed = nullptr;
    const char* convention = nullptr;
    float specificity = 1.0f;
    /// Single letters (`n`, `r`, `m`) are only credible as the trailing token of
    /// a name; `n_wood_albedo` must not be read as a normal map.
    bool tail_only = false;
};

constexpr const char* kArmSpec = "R=AmbientOcclusion,G=Roughness,B=Metallic";
constexpr const char* kRmaSpec = "R=Roughness,G=Metallic,B=AmbientOcclusion";
constexpr const char* kMraoSpec = "R=Metallic,G=Roughness,B=AmbientOcclusion";

/// The whole table. Ordered by role for readability; lookup order is irrelevant
/// because the winner is chosen by match position and length.
const std::vector<KeywordSpec>& keywords() {
    static const std::vector<KeywordSpec> table = [] {
        std::vector<KeywordSpec> t;
        auto add = [&](TextureRole role, float specificity, std::initializer_list<const char*> names) {
            for (const char* name : names) t.push_back(KeywordSpec{name, role, nullptr, nullptr, specificity, false});
        };
        auto add_tail = [&](TextureRole role, std::initializer_list<const char*> names) {
            for (const char* name : names) t.push_back(KeywordSpec{name, role, nullptr, nullptr, 0.7f, true});
        };
        auto add_conv = [&](const char* convention, std::initializer_list<const char*> names) {
            for (const char* name : names) {
                t.push_back(KeywordSpec{name, TextureRole::Normal, nullptr, convention, 1.0f, false});
            }
        };
        auto add_packed = [&](const char* spec, float specificity, std::initializer_list<const char*> names) {
            for (const char* name : names) t.push_back(KeywordSpec{name, TextureRole::Roughness, spec, nullptr, specificity, false});
        };

        // ---- base colour
        add(TextureRole::BaseColor, 1.0f,
            {"basecolor", "basecolour", "basecolormap", "basecolourmap", "albedo", "albedomap",
             "albedotexture", "diffuse", "diffusemap", "diffusecolor", "diffusecolour", "diff",
             "diffcol", "diffusetexture", "bc"});
        add(TextureRole::BaseColor, 0.78f, {"color", "colour", "base", "col"});

        // ---- metallic / roughness / glossiness / specular
        add(TextureRole::Metallic, 1.0f,
            {"metallic", "metallicmap", "metalness", "metalnessmap", "metalic", "metal", "mtl", "f0"});
        add(TextureRole::Metallic, 0.78f, {"met"});
        add(TextureRole::Roughness, 1.0f,
            {"roughness", "roughnessmap", "rougness", "rough", "roughmap", "rgh"});
        // `higloss`/`highgloss` are the same map at a higher gloss level: one
        // set, not a `_Hi` sibling. The separated spellings (`Hi-Gloss`,
        // `HiGloss`) split into `hi` + `gloss`, so `hi` is an ignorable token.
        add(TextureRole::Glossiness, 1.0f,
            {"glossiness", "glossinessmap", "gloss", "gls", "higloss", "highgloss"});
        add(TextureRole::Specular, 1.0f,
            {"specular", "specularmap", "specularlevel", "specularcolor", "speclevel", "specularmap",
             "reflection", "refl"});
        add(TextureRole::Specular, 0.8f, {"spec"});

        // ---- normal, with tangent-space convention
        add(TextureRole::Normal, 1.0f, {"normal", "normalmap", "normals", "nrm", "norm", "nor", "nrml"});
        add_conv("opengl", {"normalgl", "norgl", "nrmgl", "normgl", "normalsgl"});
        add_conv("directx", {"normaldx", "nordx", "nrmdx", "normdx", "normaldirectx", "normalsdx"});
        // Single-letter codes are credible only as the trailing *name* token of a
        // name (`T_Rock_Moss_N_4K`); a resolution suffix may still follow them.
        add_tail(TextureRole::Normal, {"n"});
        add_tail(TextureRole::Roughness, {"r"});
        add_tail(TextureRole::Metallic, {"m"});
        add_tail(TextureRole::Height, {"h"});

        // ---- height / displacement / bump
        // `depth` belongs here: 16-bit `_Depth_4k.png` / 32-bit `_Depth_8k.tif`
        // files *are* height fields in most marketplace libraries (Real
        // Displacement, Quixel), not camera depth passes.
        add(TextureRole::Height, 1.0f,
            {"height", "heightmap", "height16", "displacement", "displacementmap", "displace", "disp",
             "disp16", "dsp", "bump", "bumpmap", "bmp", "hgt", "elevation", "elev", "depth",
             "depthmap", "depth16"});

        // ---- ambient occlusion
        add(TextureRole::AmbientOcclusion, 1.0f,
            {"ambientocclusion", "ambientocclusionmap", "occlusion", "occlusionmap", "mixedao", "cavity",
             "ao"});

        // ---- emissive / opacity / transmission / subsurface
        add(TextureRole::Emissive, 1.0f,
            {"emissive", "emissivemap", "emission", "emissionmap", "emiss", "emit", "glow"});
        add(TextureRole::Emissive, 0.75f, {"em"});
        add(TextureRole::Opacity, 1.0f,
            {"opacity", "opacitymap", "alphamask", "alpha", "cutout", "transparency", "transparent",
             "mask", "masks"});
        add(TextureRole::Opacity, 0.75f, {"op"});
        add(TextureRole::Transmission, 1.0f,
            {"transmission", "transmissionmap", "translucency", "translucent", "refraction", "refract"});
        add(TextureRole::Subsurface, 1.0f,
            {"subsurface", "subsurfaceweight", "subsurfacecolor", "scattering", "scatteringweight",
             "scatter", "sss"});

        // ---- layered / advanced lobes
        add(TextureRole::Sheen, 1.0f, {"sheen", "sheenweight", "sheencolor", "sheenroughness", "sheengl"});
        add(TextureRole::ClearcoatRoughness, 1.0f,
            {"clearcoatroughness", "clearcoatrough", "coatroughness", "coatrough"});
        add(TextureRole::Clearcoat, 1.0f,
            {"clearcoat", "clearcoatweight", "clearcoatcolor", "coatweight", "coatcolor", "coat"});
        add(TextureRole::Anisotropy, 1.0f,
            {"anisotropy", "anisotropyangle", "anisotropyrotation", "anisotropic", "aniso"});
        add(TextureRole::Ior, 1.0f, {"ior", "indexofrefraction", "refractiveindex"});

        // ---- CJK map names. Dropping the vendor gate also means dropping the
        // "only ASCII asset libraries count" assumption: Chinese map names are as
        // explicit as English ones (`wood_基础色.png` is a base colour, `wood_法线`
        // a normal map). The bytes compare directly because normalization keeps
        // everything >= 0x80 as name content.
        add(TextureRole::BaseColor, 1.0f,
            {"基础色", "底色", "漫反射", "反射率", "颜色贴图"});
        add(TextureRole::BaseColor, 0.78f, {"颜色"});
        add(TextureRole::Normal, 1.0f, {"法线", "法线贴图", "法线图"});
        add(TextureRole::Roughness, 1.0f, {"粗糙度", "粗糙", "糙度"});
        add(TextureRole::Metallic, 1.0f, {"金属度", "金属性", "金属"});
        add(TextureRole::Height, 1.0f, {"高度", "高度图", "置换", "置换图", "凹凸"});
        add(TextureRole::AmbientOcclusion, 1.0f, {"环境光遮蔽", "遮蔽", "环境光"});
        add(TextureRole::Emissive, 1.0f, {"自发光", "发光"});
        add(TextureRole::Opacity, 1.0f, {"透明度", "不透明度", "遮罩"});
        add(TextureRole::Specular, 1.0f, {"镜面", "高光"});
        add(TextureRole::Glossiness, 1.0f, {"光泽度", "光泽"});

        // ---- packed composite maps
        add_packed(kArmSpec, 0.95f,
                   {"arm", "orm", "aoroughmetal", "aoroughnessmetal", "aoroughnessmetallic",
                    "occlusionroughnessmetal", "occlusionroughnessmetallic"});
        add_packed(kRmaSpec, 0.92f, {"rma"});
        add_packed(kMraoSpec, 0.9f, {"mrao"});
        return t;
    }();
    return table;
}

/// Tokens dropped from the derived set name: technical suffixes that carry no
/// material identity.
/// `hi` is here because `Hi-Gloss` / `HiGloss` normalize to `hi` + `gloss`: the
/// glossiness keyword is already consumed, and a bare `hi` left in the residual
/// would name a second set (`<material>_HI`) for the same material.
constexpr std::array<const char*, 9> kIgnorableTokens{"map", "tex", "texture", "dx",  "gl",
                                                      "directx", "opengl", "tga", "hi"};

bool is_separator(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return !(std::isalnum(u) || u >= 0x80);   // keep UTF-8 bytes: they are part of a name
}

std::string lowercase(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return out;
}

std::size_t digit_run_at(std::string_view token) {
    std::size_t n = 0;
    for (char c : token) {
        if (!std::isdigit(static_cast<unsigned char>(c))) break;
        ++n;
    }
    return n;
}

/// UDIM tiles are the four-digit numbers 1001 … 1100 (tiles U1 … U100). They
/// identify one tile of a UDIM atlas, not a different material: `1024` is a size
/// and `1800` is a dimension in millimetres, so neither may be treated as a tile.
bool is_udim_token(std::string_view token) {
    if (token.size() != 4 || token[0] != '1' || digit_run_at(token) != 4) return false;
    const int value = static_cast<int>(std::stoi(std::string(token)));
    return value >= 1001 && value <= 1100;
}

/// `2048`, `2k`, `4K`, `1024px`: the numeric size behind a resolution token.
int resolution_of_alnum(std::string_view token) {
    if (token.empty()) return 0;
    std::string_view body = token;
    if (body.size() > 2 && body.substr(body.size() - 2) == "px") body.remove_suffix(2);

    // Quixel glues the bit depth onto the size (`_Depth_8k16.tif`): the size is
    // still a resolution, the trailing `16` only says how deep the samples are.
    // Dropping the whole token instead strands the `16` as a leftover and starts
    // a second, one-map set for a material that is already complete.
    if (body.size() >= 3) {
        const std::size_t size_digits = digit_run_at(body);
        if (size_digits > 0 && size_digits + 1 < body.size() &&
            (body[size_digits] == 'k' || body[size_digits] == 'K')) {
            const std::string_view depth = body.substr(size_digits + 1);
            if (depth == "8" || depth == "16" || depth == "32") {
                body = body.substr(0, size_digits + 1);
            }
        }
    }

    const std::size_t digits = digit_run_at(body);
    if (digits == 0 || digits != body.size()) {
        // Allow the trailing `k`/`K`: `4k` was already lowercased by the caller.
        // `digits == 0` must short-circuit: `stoi("")` throws, and a name may
        // well contain the lone word `k` or `px`.
        if (digits > 0 && digits + 1 == body.size() && (body.back() == 'k' || body.back() == 'K')) {
            const int value = static_cast<int>(std::stoi(std::string(body.substr(0, digits))));
            switch (value) {
                case 1: return 1024;
                case 2: return 2048;
                case 4: return 4096;
                case 8: return 8192;
                case 16: return 16384;
                default: return 0;
            }
        }
        return 0;
    }
    const int value = static_cast<int>(std::stoi(std::string(body)));
    switch (value) {
        case 512: return 512;
        case 1024: return 1024;
        case 2048: return 2048;
        case 4096: return 4096;
        case 8192: return 8192;
        case 16384: return 16384;
        default: return 0;
    }
}

struct TokenSpan {
    std::size_t begin = 0;   // index into NormalizedName::text
    std::size_t end = 0;
};

std::vector<TokenSpan> token_spans(const NormalizedName& name) {
    std::vector<TokenSpan> spans;
    std::size_t i = 0;
    while (i < name.text.size()) {
        if (!name.boundary[i]) {
            ++i;
            continue;
        }
        std::size_t j = i + 1;
        while (j < name.text.size() && !name.boundary[j]) ++j;
        spans.push_back(TokenSpan{i, j});
        i = j;
    }
    return spans;
}

bool is_ignorable_token(std::string_view token_lower) {
    for (const char* needle : kIgnorableTokens) {
        if (token_lower == needle) return true;
    }
    return false;
}

}  // namespace

NormalizedName normalize_name(std::string_view stem) {
    NormalizedName out;
    out.text.reserve(stem.size());
    out.boundary.reserve(stem.size());

    bool pending_boundary = true;
    char previous = '\0';
    std::size_t index = 0;
    for (char c : stem) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x80 && !std::isalnum(u)) {
            pending_boundary = true;
            previous = '\0';
            ++index;
            continue;
        }
        // A lower→upper transition starts a new token (`BaseColor`, `nrmDX`),
        // unless it continues a resolution suffix (`4K`).
        const bool camel = previous != '\0' &&
                           std::islower(static_cast<unsigned char>(previous)) &&
                           std::isupper(u);
        const bool resolution_k = previous != '\0' && std::isdigit(static_cast<unsigned char>(previous)) &&
                                  (c == 'K' || c == 'k');
        out.boundary.push_back(pending_boundary || (camel && !resolution_k));
        out.text.push_back(static_cast<char>(std::tolower(u)));
        out.origin.push_back(index);
        pending_boundary = false;
        previous = c;
        ++index;
    }

    // `BaseColor4K` and `Normal1001` glue a size suffix onto the word without a
    // separator, so the camel rule leaves `color4k` as one token and the keyword
    // never sees a boundary. Split the suffix off whenever the digits (plus an
    // optional `k`/`px`) read as a resolution or a UDIM tile: `v2` in
    // `my.material.v2.diffuse` stays glued because `2` is not a size.
    const std::size_t size = out.text.size();
    std::size_t i = 0;
    while (i < size) {
        if (!std::isdigit(static_cast<unsigned char>(out.text[i]))) {
            ++i;
            continue;
        }
        std::size_t digits_end = i;
        while (digits_end < size && std::isdigit(static_cast<unsigned char>(out.text[digits_end]))) {
            ++digits_end;
        }
        std::size_t token_end = digits_end;
        if (token_end < size && out.text[token_end] == 'k') {
            ++token_end;
            // `8k16` glues a bit-depth marker onto the size. Keeping the marker
            // inside the size token is what stops the `16` from surviving as a
            // leftover and splitting the material into a one-map twin set.
            const std::string_view tail(out.text.data() + token_end, size - token_end);
            for (const std::string_view marker : {"16", "32", "8"}) {
                if (tail.size() < marker.size() || tail.substr(0, marker.size()) != marker) continue;
                if (tail.size() > marker.size() &&
                    std::isdigit(static_cast<unsigned char>(tail[marker.size()]))) {
                    continue;
                }
                token_end += marker.size();
                break;
            }
        } else if (token_end + 1 < size && out.text[token_end] == 'p' && out.text[token_end + 1] == 'x') {
            token_end += 2;
        }
        const std::string_view run(out.text.data() + i, digits_end - i);
        const std::string_view token(out.text.data() + i, token_end - i);
        const bool is_size = resolution_of_alnum(token) != 0 || is_udim_token(run);
        if (is_size) {
            if (i > 0) out.boundary[i] = true;
            if (token_end < size) out.boundary[token_end] = true;
            i = token_end;
        } else {
            i = digits_end;
        }
    }
    return out;
}

int resolution_of_token(std::string_view token) {
    const std::string lower = lowercase(token);
    // Strip surrounding separators so `_2k_` and `2K` behave alike.
    std::size_t begin = 0;
    std::size_t end = lower.size();
    while (begin < end && !std::isalnum(static_cast<unsigned char>(lower[begin]))) ++begin;
    while (end > begin && !std::isalnum(static_cast<unsigned char>(lower[end - 1]))) --end;
    return resolution_of_alnum(std::string_view(lower).substr(begin, end - begin));
}

int format_priority(std::string_view extension) {
    static const std::unordered_map<std::string, int> kPriority{
        {".exr", 100}, {".hdr", 90}, {".tif", 95},  {".tiff", 95}, {".png", 85},
        {".tga", 80},  {".dds", 70}, {".jpg", 60},  {".jpeg", 60}, {".bmp", 50},
        {".ktx2", 40},
    };
    const auto it = kPriority.find(lowercase(extension));
    return it == kPriority.end() ? 0 : it->second;
}

std::vector<PackedChannel> parse_packed_channels(std::string_view spec) {
    std::vector<PackedChannel> out;
    std::string item;
    auto flush = [&]() {
        const auto eq = item.find('=');
        if (eq != std::string::npos) {
            const std::string channel = item.substr(0, eq);
            const std::string role_name = item.substr(eq + 1);
            std::uint32_t mask = 0;
            if (channel == "R") mask = 0x1;
            else if (channel == "G") mask = 0x2;
            else if (channel == "B") mask = 0x4;
            else if (channel == "A") mask = 0x8;
            if (mask != 0) {
                if (const auto role = role_from_string(role_name); role.has_value()) {
                    out.push_back(PackedChannel{mask, *role});
                }
            }
        }
        item.clear();
    };
    for (char c : spec) {
        if (c == ',') flush();
        else item.push_back(c);
    }
    flush();
    return out;
}

NameMatch match_texture_name(std::string_view filename) {
    NameMatch match;

    const std::size_t dot = filename.find_last_of('.');
    const std::size_t slash = filename.find_last_of("/\\");
    const bool has_extension = dot != std::string_view::npos &&
                               (slash == std::string_view::npos || dot > slash);
    const std::string_view stem = has_extension ? filename.substr(0, dot) : filename;
    const std::string_view extension = has_extension ? filename.substr(dot) : std::string_view{};
    const std::string original(stem);
    match.format_priority = format_priority(extension);

    const NormalizedName name = normalize_name(stem);
    if (name.text.empty()) return match;

    const std::vector<TokenSpan> spans = token_spans(name);

    // Trailing-code keywords (`n`, `m`, `r`, `h`) must be the last token that
    // carries name information. A resolution or UDIM suffix may follow -- that is
    // exactly the `T_Rock_Moss_N_4K` layout -- but a real word must not.
    auto only_trailing_noise = [&](std::size_t after) {
        for (const TokenSpan& span : spans) {
            if (span.end <= after) continue;
            const std::string_view token(name.text.data() + span.begin, span.end - span.begin);
            if (resolution_of_alnum(token) != 0) continue;
            if (is_udim_token(token)) continue;
            if (is_ignorable_token(token)) continue;
            return false;
        }
        return true;
    };

    // ---- keyword search: furthest end wins, then longest keyword
    std::size_t best_begin = 0;
    std::size_t best_end = 0;
    const KeywordSpec* best = nullptr;
    for (const auto& spec : keywords()) {
        const std::string_view keyword(spec.keyword);
        if (keyword.empty() || keyword.size() > name.text.size()) continue;
        for (std::size_t i = 0; i + keyword.size() <= name.text.size(); ++i) {
            if (!name.boundary[i]) continue;
            const std::size_t end = i + keyword.size();
            if (end < name.text.size() && !name.boundary[end]) continue;
            if (name.text.compare(i, keyword.size(), keyword) != 0) continue;
            if (spec.tail_only && !only_trailing_noise(end)) continue;
            const bool better = best == nullptr || end > best_end ||
                                (end == best_end && keyword.size() > (best_end - best_begin));
            if (better) {
                best = &spec;
                best_begin = i;
                best_end = end;
            }
        }
    }
    if (best == nullptr) return match;

    match.matched = true;
    match.role = best->role;
    match.keyword = best->keyword;
    match.specificity = best->specificity;
    match.convention = best->convention != nullptr ? best->convention : "";
    if (best->packed != nullptr) {
        match.packed = parse_packed_channels(best->packed);
        // A packed map carries several roles in one file: report the channels it
        // actually fills so consumers can tell it apart from a full RGBA set.
        std::uint32_t filled = 0;
        for (const PackedChannel& channel : match.packed) filled |= channel.mask;
        if (filled != 0) match.channel_mask = filled;
    }

    // ---- derived name: drop the matched keyword, resolution and UDIM tokens
    std::string leftover;
    for (const TokenSpan& span : spans) {
        const bool covered = span.begin < best_end && span.end > best_begin;
        if (covered) continue;
        std::string_view token(name.text.data() + span.begin, span.end - span.begin);
        if (const int pixels = resolution_of_alnum(token); pixels != 0) {
            match.resolution = std::max(match.resolution, pixels);
            continue;
        }
        if (is_udim_token(token)) {
            if (match.udim.empty()) match.udim = std::string(token);
            continue;
        }
        if (is_ignorable_token(token)) continue;
        if (!leftover.empty()) leftover.push_back('_');
        // Copy the surviving token from the original stem so the derived name
        // keeps its casing: the normalized index has no separators in it.
        const std::size_t from = name.origin[span.begin];
        const std::size_t to = name.origin[span.end - 1];
        leftover.append(original, from, to - from + 1);
    }
    match.leftover = leftover;
    return match;
}

std::size_t keyword_count() { return keywords().size(); }

}  // namespace sbp
