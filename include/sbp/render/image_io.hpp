// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <vector>

#include "sbp/core/result.hpp"
#include "sbp/pbr/material.hpp"
#include "sbp/render/backend.hpp"

namespace sbp {

/// CPU-side RGBA float texture. Data is converted to linear (or left raw for
/// data maps) at load time, so the shading loop never repeats the colour decode.
///
/// Decoder coverage: PNG (8/16-bit), JPEG, BMP, TGA, PSD, GIF via stb_image;
/// Radiance HDR via stbi_loadf; TIFF (strips/tiles, none/LZW/Deflate/PackBits,
/// 8/16-bit, grey/RGB/RGBA) via the built-in reader; EXR via the built-in
/// tinyexr (ZIP family) with an OpenEXR fallback for DWAA/DWAB when built with
/// SBP_WITH_EXR.
struct Texture2D {
    int width = 0;
    int height = 0;
    int source_channels = 0;
    int bit_depth = 8;
    std::vector<float> data;   // 4 floats per pixel

    [[nodiscard]] bool empty() const noexcept { return data.empty(); }
    [[nodiscard]] bool load(const std::string& path, ColorSpace colorspace, std::string& error);
    void texel(int x, int y, float* out_rgba) const;
    void sample(float u, float v, float* out_rgba) const;   // bilinear + repeat
};

}  // namespace sbp
