// SPDX-License-Identifier: MIT
#include "sbp/pbr/material.hpp"

#include <array>
#include <cstring>

namespace sbp {

namespace {

struct RoleName {
    TextureRole role;
    const char* name;
};

constexpr std::array<RoleName, 18> kRoleNames{{
    {TextureRole::Unknown, "Unknown"},
    {TextureRole::BaseColor, "BaseColor"},
    {TextureRole::Metallic, "Metallic"},
    {TextureRole::Roughness, "Roughness"},
    {TextureRole::Normal, "Normal"},
    {TextureRole::Height, "Height"},
    {TextureRole::AmbientOcclusion, "AmbientOcclusion"},
    {TextureRole::Emissive, "Emissive"},
    {TextureRole::Opacity, "Opacity"},
    {TextureRole::Specular, "Specular"},
    {TextureRole::Glossiness, "Glossiness"},
    {TextureRole::Sheen, "Sheen"},
    {TextureRole::Clearcoat, "Clearcoat"},
    {TextureRole::ClearcoatRoughness, "ClearcoatRoughness"},
    {TextureRole::Anisotropy, "Anisotropy"},
    {TextureRole::Transmission, "Transmission"},
    {TextureRole::Ior, "Ior"},
    {TextureRole::Subsurface, "Subsurface"},
}};

bool iequals(const std::string& a, const char* b) {
    const std::size_t n = std::strlen(b);
    if (a.size() != n) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const char ca = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + 32) : a[i];
        const char cb = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] + 32) : b[i];
        if (ca != cb) return false;
    }
    return true;
}

}  // namespace

const char* to_string(TextureRole role) {
    for (const auto& entry : kRoleNames) {
        if (entry.role == role) return entry.name;
    }
    return "Unknown";
}

const char* to_string(MaterialModel model) {
    switch (model) {
        case MaterialModel::MetallicRoughness: return "MetallicRoughness";
        case MaterialModel::SpecularGlossiness: return "SpecularGlossiness";
        case MaterialModel::OpenPbr: return "OpenPbr";
        case MaterialModel::Unknown: break;
    }
    return "Unknown";
}

const char* to_string(ColorSpace space) {
    switch (space) {
        case ColorSpace::Srgb: return "Srgb";
        case ColorSpace::Linear: return "Linear";
        case ColorSpace::Raw: return "Raw";
    }
    return "Linear";
}

std::optional<TextureRole> role_from_string(const std::string& s) {
    for (const auto& entry : kRoleNames) {
        // Accept both the exact enum name and a lowercase/underscored variant.
        if (iequals(s, entry.name)) return entry.role;
    }
    static const std::array<std::pair<const char*, TextureRole>, 12> kAliases{{
        {"base_color", TextureRole::BaseColor},
        {"basecolor", TextureRole::BaseColor},
        {"albedo", TextureRole::BaseColor},
        {"rough", TextureRole::Roughness},
        {"metal", TextureRole::Metallic},
        {"metalness", TextureRole::Metallic},
        {"ao", TextureRole::AmbientOcclusion},
        {"occlusion", TextureRole::AmbientOcclusion},
        {"disp", TextureRole::Height},
        {"displacement", TextureRole::Height},
        {"gloss", TextureRole::Glossiness},
        {"emit", TextureRole::Emissive},
    }};
    for (const auto& [name, role] : kAliases) {
        if (iequals(s, name)) return role;
    }
    return std::nullopt;
}

std::optional<MaterialModel> model_from_string(const std::string& s) {
    if (iequals(s, "MetallicRoughness") || iequals(s, "metallic_roughness") || iequals(s, "mr")) {
        return MaterialModel::MetallicRoughness;
    }
    if (iequals(s, "SpecularGlossiness") || iequals(s, "specular_glossiness") || iequals(s, "sg")) {
        return MaterialModel::SpecularGlossiness;
    }
    if (iequals(s, "OpenPbr") || iequals(s, "openpbr") || iequals(s, "open_pbr")) {
        return MaterialModel::OpenPbr;
    }
    return std::nullopt;
}

std::optional<ColorSpace> colorspace_from_string(const std::string& s) {
    if (iequals(s, "sRGB") || iequals(s, "srgb")) return ColorSpace::Srgb;
    if (iequals(s, "linear")) return ColorSpace::Linear;
    if (iequals(s, "raw") || iequals(s, "data")) return ColorSpace::Raw;
    return std::nullopt;
}

std::vector<TextureRole> required_roles(MaterialModel model) {
    switch (model) {
        case MaterialModel::SpecularGlossiness:
            return {TextureRole::BaseColor, TextureRole::Normal, TextureRole::Glossiness,
                    TextureRole::Specular};
        case MaterialModel::MetallicRoughness:
        case MaterialModel::OpenPbr:
        case MaterialModel::Unknown:
            break;
    }
    return {TextureRole::BaseColor, TextureRole::Normal, TextureRole::Roughness,
            TextureRole::Metallic};
}

}  // namespace sbp
