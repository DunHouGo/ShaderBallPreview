// SPDX-License-Identifier: MIT
#pragma once

#include <string>

#include "sbp/render/image_io.hpp"

namespace sbp::detail {

/// Decodes an OpenEXR file (scanline or tiled, any compression incl. DWAA/DWAB)
/// into `out` using OpenEXR. EXR data is linear by definition, so no sRGB decode
/// is applied even when the binding declares ColorSpace::Srgb.
bool load_exr_texture(const std::string& path, Texture2D& out, std::string& error);

/// Decodes an OpenEXR file with the vendored tinyexr (NONE/RLE/ZIPS/ZIP/PIZ/
/// PXR24). Compiled in unconditionally, so ZIP-family EXR works without any
/// extra runtime dependency; DWAA/DWAB must go through load_exr_texture().
bool load_exr_with_tinyexr(const std::string& path, Texture2D& out, std::string& error);

/// Encodes an 8-bit RGBA image as fp32 EXR (ZIP compressed).
bool write_exr_rgba8(const ImageBuffer& image, const std::string& path, std::string& error);

}  // namespace sbp::detail
