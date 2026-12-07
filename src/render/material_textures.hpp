// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "sbp/pbr/material.hpp"
#include "sbp/render/image_io.hpp"

namespace sbp {

/// One resolved texture binding for a shading slot. A slot is valid when the
/// underlying texture decoded successfully; packed maps select a channel.
struct TextureSlot {
    const Texture2D* tex = nullptr;
    int channel = -1;       // -1 = use R (or luminance), 0..3 = RGBA
    bool flip_green = false;

    [[nodiscard]] bool valid() const noexcept { return tex != nullptr && !tex->empty(); }
};

/// Slot set shared by every backend, so CPU and GPU shading cannot diverge on
/// which texture feeds which input.
struct MaterialTextures {
    TextureSlot base;
    TextureSlot normal;
    TextureSlot height;
    TextureSlot roughness;
    TextureSlot metallic;
    TextureSlot ao;
    TextureSlot emissive;
    TextureSlot specular;

    bool spec_glossiness = false;
    int loaded = 0;
    int failed = 0;
    std::vector<std::string> warnings;

    // Decoded pixels are owned here; slots point into this map.
    std::unordered_map<std::string, Texture2D> storage;

    void clear();
};

/// Decodes every binding once (keyed by path + colorspace) and fills the first
/// loadable binding per role. Dedicated maps win over packed ones because the
/// detector emits them first; unreadable maps are skipped with a warning.
[[nodiscard]] bool resolve_material_textures(const MaterialSet& material,
                                             MaterialTextures& out,
                                             std::string& error);

}  // namespace sbp
