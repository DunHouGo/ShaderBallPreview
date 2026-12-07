// SPDX-License-Identifier: MIT
#include "material_textures.hpp"

#include <cstdint>

#include "sbp/core/log.hpp"

namespace sbp {

void MaterialTextures::clear() {
    base = TextureSlot{};
    normal = TextureSlot{};
    height = TextureSlot{};
    roughness = TextureSlot{};
    metallic = TextureSlot{};
    ao = TextureSlot{};
    emissive = TextureSlot{};
    specular = TextureSlot{};
    spec_glossiness = false;
    loaded = 0;
    failed = 0;
    warnings.clear();
    storage.clear();
}

namespace {

TextureSlot* slot_for_role(MaterialTextures& textures, TextureRole role) {
    switch (role) {
        case TextureRole::BaseColor: return &textures.base;
        case TextureRole::Normal: return &textures.normal;
        case TextureRole::Height: return &textures.height;
        case TextureRole::Roughness: return &textures.roughness;
        case TextureRole::Metallic: return &textures.metallic;
        case TextureRole::AmbientOcclusion: return &textures.ao;
        case TextureRole::Emissive: return &textures.emissive;
        case TextureRole::Specular: return &textures.specular;
        default: return nullptr;
    }
}

bool looks_like_directx_normals(const MapBinding& binding) {
    const std::string evidence = binding.evidence + binding.relative_path;
    return evidence.find("dx") != std::string::npos ||
           evidence.find("directx") != std::string::npos;
}

int channel_from_mask(std::uint32_t mask) {
    switch (mask) {
        case 0x2: return 1;   // G
        case 0x4: return 2;   // B
        case 0x8: return 3;   // A
        case 0x3: return 0;   // RG -> R is the data channel
        default: return -1;   // RGB(A) or R
    }
}

}  // namespace

bool resolve_material_textures(const MaterialSet& material, MaterialTextures& out,
                               std::string& error) {
    out.clear();

    for (const auto& binding : material.maps) {
        if (binding.path.empty()) continue;
        const std::string key = binding.path + "|" + to_string(binding.colorspace);

        auto it = out.storage.find(key);
        if (it == out.storage.end()) {
            Texture2D texture;
            std::string decode_error;
            if (texture.load(binding.path, binding.colorspace, decode_error)) {
                ++out.loaded;
            } else {
                ++out.failed;
                out.warnings.push_back("texture-unreadable: " + binding.relative_path + " (" +
                                       decode_error + ")");
            }
            it = out.storage.emplace(key, std::move(texture)).first;
        }
        if (it->second.empty()) continue;

        TextureSlot slot;
        slot.tex = &it->second;
        slot.channel = channel_from_mask(binding.channel_mask);
        if (binding.role == TextureRole::Normal) slot.flip_green = looks_like_directx_normals(binding);

        // First loadable binding wins: maps are ordered dedicated-before-packed.
        if (TextureSlot* target = slot_for_role(out, binding.role);
            target != nullptr && !target->valid()) {
            *target = slot;
        }
    }

    out.spec_glossiness = material.model == MaterialModel::SpecularGlossiness;
    if (!out.normal.valid() && out.height.valid()) {
        out.warnings.push_back("normal-map-missing: using displacement bump");
    }
    if (out.loaded == 0 && !material.maps.empty()) {
        error = "no texture could be decoded for this material";
        return false;
    }
    return true;
}

}  // namespace sbp
