// SPDX-License-Identifier: MIT
#pragma once

#include <string>

#include "sbp/render/image_io.hpp"

namespace sbp::detail {

/// Decodes a baseline TIFF texture into linear/raw RGBA floats.
///
/// Coverage: strips and tiles, chunky layout (PlanarConfiguration = 1),
/// compression none / LZW / Deflate (8 and 32946) / PackBits, 8- and 16-bit
/// unsigned samples plus 32-bit IEEE float samples, Predictor 1 and 2,
/// photometric BlackIsZero / WhiteIsZero / RGB / Palette.
///
/// Not covered (reported as errors, never silently mis-decoded): CMYK/YCbCr
/// photometrics, JPEG-in-TIFF, CCITT fax, planar (separate plane) layout.
bool load_tiff_texture(const std::string& path, Texture2D& out, std::string& error);

}  // namespace sbp::detail
