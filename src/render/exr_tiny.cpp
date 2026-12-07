// SPDX-License-Identifier: MIT
//
// tinyexr-backed EXR decode/encode.
//
// Coverage: NONE / RLE / ZIPS / ZIP / PIZ / PXR24, scanline and tiled,
// RGB(A) or a single luminance channel. DWAA/DWAB are *not* covered by
// tinyexr; the caller falls back to the OpenEXR decoder (exr_io.cpp) when this
// build links it. This TU deliberately has no policy: it only reports failure.
//
// The vendored implementation lives in third_party/tinyexr (BSD-3-Clause) and
// uses the vendored miniz (MIT) for zip inflate.

#define TINYEXR_IMPLEMENTATION
#define TINYEXR_USE_MINIZ 1
#define TINYEXR_USE_OPENMP 0

#include "tinyexr.h"

#include <cstdlib>
#include <string>
#include <vector>

#include "exr_io.hpp"

namespace sbp::detail {

namespace {

// LoadEXR() hands back a malloc'd float RGBA buffer; copying it straight into
// the texture keeps the allocator boundary clean.
bool adopt_rgba(float* rgba, int width, int height, Texture2D& out, std::string& error) {
    if (rgba == nullptr || width <= 0 || height <= 0) {
        std::free(rgba);
        error = "EXR decoded to an empty image";
        return false;
    }
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    out.width = width;
    out.height = height;
    out.source_channels = 4;
    out.bit_depth = 32;
    out.data.assign(rgba, rgba + count * 4u);
    std::free(rgba);
    return true;
}

}  // namespace

bool load_exr_with_tinyexr(const std::string& path, Texture2D& out, std::string& error) {
    float* rgba = nullptr;
    int width = 0;
    int height = 0;
    const char* err = nullptr;
    const int ret = LoadEXR(&rgba, &width, &height, path.c_str(), &err);
    if (ret != TINYEXR_SUCCESS) {
        error = err != nullptr ? err : "tinyexr failed to decode the file";
        if (err != nullptr) FreeEXRErrorMessage(err);
        std::free(rgba);
        return false;
    }
    return adopt_rgba(rgba, width, height, out, error);
}

bool write_exr_rgba8(const ImageBuffer& image, const std::string& path, std::string& error) {
    if (image.width == 0 || image.height == 0 || image.pixels.empty()) {
        error = "cannot write an empty image";
        return false;
    }
    const std::size_t count =
        static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height);
    std::vector<float> rgba8(count * 4u);
    for (std::size_t i = 0; i < count * 4u; ++i) {
        rgba8[i] = static_cast<float>(image.pixels[i]) / 255.0f;
    }
    const char* err = nullptr;
    // fp32 keeps the 8-bit values exact; ZIP compression is the tinyexr default.
    const int ret = SaveEXR(rgba8.data(), static_cast<int>(image.width),
                            static_cast<int>(image.height), 4, 0, path.c_str(), &err);
    if (ret != TINYEXR_SUCCESS) {
        error = err != nullptr ? err : "tinyexr failed to encode the file";
        if (err != nullptr) FreeEXRErrorMessage(err);
        return false;
    }
    return true;
}

}  // namespace sbp::detail
