// SPDX-License-Identifier: MIT
#pragma once

#include <string>

#include "sbp/render/image_io.hpp"

namespace sbp::detail {

/// Decodes an OpenEXR file (scanline or tiled, any compression incl. DWAA/DWAB)
/// into `out`. EXR data is linear by definition, so no sRGB decode is applied
/// even when the binding declares ColorSpace::Srgb.
bool load_exr_texture(const std::string& path, Texture2D& out, std::string& error);

}  // namespace sbp::detail
