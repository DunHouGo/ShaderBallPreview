// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sbp {

/// Canonical texture roles. Internal naming is role-based; vendor dialects are
/// mapped onto these values by the naming profile rules (see profiles/*.json).
enum class TextureRole : std::uint8_t {
    Unknown = 0,
    BaseColor,
    Metallic,
    Roughness,
    Normal,
    Height,           // displacement / bump
    AmbientOcclusion,
    Emissive,
    Opacity,
    Specular,
    Glossiness,
    Sheen,
    Clearcoat,
    ClearcoatRoughness,
    Anisotropy,
    Transmission,
    Ior,
    Subsurface,
    Count_
};

/// PBR material model the set is interpreted as.
enum class MaterialModel : std::uint8_t {
    Unknown = 0,
    MetallicRoughness,   // glTF / OpenPBR-compatible default
    SpecularGlossiness,
    OpenPbr,
};

enum class ColorSpace : std::uint8_t {
    Srgb = 0,   // basecolor, emissive, opacity
    Linear,     // normal, metallic, roughness, height, AO, masks
    Raw,        // data maps that must not be gamma-decoded twice
};

/// A single resolved texture binding.
struct MapBinding {
    TextureRole role = TextureRole::Unknown;
    std::string path;            // absolute path on disk
    std::string relative_path;   // relative to the set root, for stable JSON
    ColorSpace colorspace = ColorSpace::Linear;
    float confidence = 0.0f;     // 0..1, see detect/confidence.md
    std::string matched_rule;    // rule id that won, empty for manual override
    std::string evidence;        // normalized token / regex hit, for audit
    std::uint32_t channel_mask = 0xF;  // packed maps: 1=R 2=G 4=B 8=A
    int resolution = 0;          // pixels decoded from `_1k` / `_2048`; 0 when unnamed
};

/// Fast content fingerprint used to decide whether a sidecar is still valid.
/// Not cryptographic: size + mtime + FNV-1a over sampled blocks.
struct TextureFingerprint {
    std::string relative_path;
    std::uint64_t size = 0;
    std::int64_t mtime_ns = 0;
    std::uint64_t hash64 = 0;
};

/// All texture bindings that belong to one material.
struct MaterialSet {
    std::string id;              // stable hash of set root + basename
    std::string name;            // display name (basename with role tokens stripped)
    std::string source_dir;
    MaterialModel model = MaterialModel::MetallicRoughness;
    std::vector<MapBinding> maps;
    std::vector<std::string> warnings;   // low confidence, missing required maps, ...
    /// Which fallback rule file contributed, if any: `generic` means the
    /// vendor-neutral keyword table did all the work, `mixed` means several rule
    /// files matched. This is attribution, not a vendor guess.
    std::string profile_id;
    float confidence = 0.0f;             // aggregate set confidence
    std::string sidecar_path;            // <name>.pbr.json when cached
    std::int64_t detected_at_epoch = 0;
    std::vector<TextureFingerprint> fingerprints;

    [[nodiscard]] const MapBinding* find(TextureRole role) const {
        for (const auto& m : maps) {
            if (m.role == role) return &m;
        }
        return nullptr;
    }
};

[[nodiscard]] const char* to_string(TextureRole role);
[[nodiscard]] const char* to_string(MaterialModel model);
[[nodiscard]] const char* to_string(ColorSpace space);

[[nodiscard]] std::optional<TextureRole> role_from_string(const std::string& s);
[[nodiscard]] std::optional<MaterialModel> model_from_string(const std::string& s);
[[nodiscard]] std::optional<ColorSpace> colorspace_from_string(const std::string& s);

/// Maps that a well-formed metallic-roughness set should contain.
[[nodiscard]] std::vector<TextureRole> required_roles(MaterialModel model);

}  // namespace sbp
