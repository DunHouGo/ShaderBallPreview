// SPDX-License-Identifier: MIT
#include <atomic>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#if defined(SBP_HAVE_TINYEXR)
#include "exr_io.hpp"
#elif defined(SBP_HAVE_OPENEXR)
#include "exr_io.hpp"
#endif
#include "tiff_io.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "sbp/core/log.hpp"
#include "sbp/core/paths.hpp"
#include "sbp/render/image_io.hpp"
#include <webp/encode.h>

namespace fs = std::filesystem;

namespace sbp {

namespace {

float srgb_to_linear(float c) {
    if (c <= 0.04045f) return c / 12.92f;
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

bool is_16_bit(const std::string& path) {
    int x = 0;
    int y = 0;
    int channels = 0;
    return stbi_is_16_bit(path.c_str()) != 0 && stbi_info(path.c_str(), &x, &y, &channels) != 0;
}

std::string extension_of(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return {};
    std::string ext = path.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

}  // namespace

bool Texture2D::load(const std::string& path, ColorSpace colorspace, std::string& error) {
    const std::string ext = extension_of(path);
    // `path` is UTF-8; every decoder below funnels into fopen(), which Microsoft's
    // CRT reads in the ANSI code page, so the decoders get the native spelling.
    const std::string native = utf8_to_native(path);

    if (ext == ".exr") {
        // tinyexr first: it needs no runtime dependency and covers the ZIP/PIZ
        // family. Files it cannot handle (DWAA/DWAB, multipart, deep) fall
        // through to OpenEXR when that decoder is linked in.
        std::string tiny_error;
#if defined(SBP_HAVE_TINYEXR)
        if (sbp::detail::load_exr_with_tinyexr(native, *this, tiny_error)) return true;
#endif
#if defined(SBP_HAVE_OPENEXR)
        std::string openexr_error;
        if (sbp::detail::load_exr_texture(native, *this, openexr_error)) return true;
        error = "EXR decode failed (tinyexr: " + tiny_error + "; OpenEXR: " + openexr_error + ")";
#else
        error = "EXR decode failed (" + tiny_error +
                "); this build has no OpenEXR, which is required for DWAA/DWAB "
                "(see docs/USAGE.md §7)";
#endif
        return false;
    }

    if (ext == ".tif" || ext == ".tiff") {
        // TIFF is linear/raw data: no sRGB decode, same as EXR.
        return sbp::detail::load_tiff_texture(native, *this, error);
    }

    if (ext == ".hdr") {
        int w = 0;
        int h = 0;
        int channels = 0;
        float* pixels = stbi_loadf(native.c_str(), &w, &h, &channels, 0);
        if (pixels == nullptr) {
            error = std::string("stbi_loadf failed: ") + stbi_failure_reason();
            return false;
        }
        if (w <= 0 || h <= 0 || channels < 1) {
            stbi_image_free(pixels);
            error = "decoded image has invalid dimensions";
            return false;
        }
        width = w;
        height = h;
        source_channels = channels;
        bit_depth = 32;
        // Radiance HDR is already linear: no colour transform is applied.
        data.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0.0f);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const std::size_t src = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                         static_cast<std::size_t>(x)) *
                                        static_cast<std::size_t>(channels);
                const std::size_t dst = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                         static_cast<std::size_t>(x)) *
                                        4u;
                const float r = pixels[src];
                data[dst + 0] = r;
                data[dst + 1] = channels > 1 ? pixels[src + 1] : r;
                data[dst + 2] = channels > 2 ? pixels[src + 2] : r;
                data[dst + 3] = 1.0f;
            }
        }
        stbi_image_free(pixels);
        return true;
    }

    const bool known = ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" ||
                       ext == ".tga" || ext == ".psd" || ext == ".gif";
    if (!known) {
        error = "unsupported texture format '" + ext + "' (PNG/JPG/BMP/TGA/PSD/GIF/EXR/HDR)";
        return false;
    }

    int w = 0;
    int h = 0;
    int channels = 0;
    const bool sixteen = is_16_bit(native);
    const float scale = sixteen ? 1.0f / 65535.0f : 1.0f / 255.0f;

    std::vector<float> pixels;
    if (sixteen) {
        stbi_us* data16 = stbi_load_16(native.c_str(), &w, &h, &channels, 0);
        if (data16 == nullptr) {
            error = std::string("stbi_load_16 failed: ") + stbi_failure_reason();
            return false;
        }
        pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) *
                      static_cast<std::size_t>(channels));
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            pixels[i] = static_cast<float>(data16[i]) * scale;
        }
        stbi_image_free(data16);
    } else {
        unsigned char* data8 = stbi_load(native.c_str(), &w, &h, &channels, 0);
        if (data8 == nullptr) {
            error = std::string("stbi_load failed: ") + stbi_failure_reason();
            return false;
        }
        pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) *
                      static_cast<std::size_t>(channels));
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            pixels[i] = static_cast<float>(data8[i]) * scale;
        }
        stbi_image_free(data8);
    }

    if (w <= 0 || h <= 0 || channels < 1) {
        error = "decoded image has invalid dimensions";
        return false;
    }

    width = w;
    height = h;
    source_channels = channels;
    bit_depth = sixteen ? 16 : 8;
    data.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0.0f);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t src = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                     static_cast<std::size_t>(x)) *
                                    static_cast<std::size_t>(channels);
            const std::size_t dst = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                     static_cast<std::size_t>(x)) *
                                    4u;
            float r = pixels[src];
            float g = channels > 1 ? pixels[src + 1] : r;
            float b = channels > 2 ? pixels[src + 2] : r;
            const float a = channels > 3 ? pixels[src + 3] : 1.0f;

            if (colorspace == ColorSpace::Srgb) {
                r = srgb_to_linear(r);
                g = srgb_to_linear(g);
                b = srgb_to_linear(b);
            }
            data[dst + 0] = r;
            data[dst + 1] = g;
            data[dst + 2] = b;
            data[dst + 3] = a;
        }
    }
    return true;
}

void Texture2D::texel(int x, int y, float* out_rgba) const {
    if (empty()) {
        out_rgba[0] = out_rgba[1] = out_rgba[2] = 0.0f;
        out_rgba[3] = 1.0f;
        return;
    }
    // Repeat wrap; negative coordinates must wrap into range.
    x %= width;
    if (x < 0) x += width;
    y %= height;
    if (y < 0) y += height;
    const std::size_t idx =
        (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
         static_cast<std::size_t>(x)) *
        4u;
    out_rgba[0] = data[idx + 0];
    out_rgba[1] = data[idx + 1];
    out_rgba[2] = data[idx + 2];
    out_rgba[3] = data[idx + 3];
}

void Texture2D::sample(float u, float v, float* out_rgba) const {
    if (empty()) {
        out_rgba[0] = out_rgba[1] = out_rgba[2] = 0.0f;
        out_rgba[3] = 1.0f;
        return;
    }
    u = u - std::floor(u);
    v = v - std::floor(v);
    const float fx = u * static_cast<float>(width) - 0.5f;
    const float fy = v * static_cast<float>(height) - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    float c00[4];
    float c10[4];
    float c01[4];
    float c11[4];
    texel(x0, y0, c00);
    texel(x0 + 1, y0, c10);
    texel(x0, y0 + 1, c01);
    texel(x0 + 1, y0 + 1, c11);
    for (int i = 0; i < 4; ++i) {
        const float top = c00[i] * (1.0f - tx) + c10[i] * tx;
        const float bottom = c01[i] * (1.0f - tx) + c11[i] * tx;
        out_rgba[i] = top * (1.0f - ty) + bottom * ty;
    }
}

Result<bool> write_image(const ImageBuffer& image, const std::string& path) {
    if (image.empty() || image.width == 0 || image.height == 0) {
        return make_error(ErrorCode::InvalidArgument, "empty image", path);
    }
    const std::string ext = extension_of(path);
    const fs::path target = path_from_utf8(path);
    const int w = static_cast<int>(image.width);
    const int h = static_cast<int>(image.height);

    // Encode to a sibling temporary file and rename it into place. A crash or a
    // full disk then leaves either the previous preview or nothing, never a
    // truncated PNG that a resumed batch would happily skip as "already done".
    static std::atomic<std::uint64_t> counter{0};
    const std::string temp_path =
        path + ".tmp" + std::to_string(counter.fetch_add(1)) + ext;
    // The encoders below all fopen() their argument, which the CRT reads in the
    // ANSI code page: they get the native spelling, the renames stay UTF-8.
    const fs::path temp_file = path_from_utf8(temp_path);
    const std::string temp_native = path_native(temp_file);

    int ok = 0;
    std::string encode_error;
    if (ext == ".png") {
        ok = stbi_write_png(temp_native.c_str(), w, h, 4, image.pixels.data(), w * 4);
    } else if (ext == ".jpg" || ext == ".jpeg") {
        ok = stbi_write_jpg(temp_native.c_str(), w, h, 4, image.pixels.data(), 92);
    } else if (ext == ".exr") {
#if defined(SBP_HAVE_TINYEXR)
        if (!sbp::detail::write_exr_rgba8(image, temp_native, encode_error)) {
            std::error_code remove_ec;
            fs::remove(temp_file, remove_ec);
            return make_error(ErrorCode::IoError, "EXR encode failed: " + encode_error, path);
        }
        ok = 1;
#else
        return make_error(ErrorCode::Unsupported,
                          "EXR output requires the built-in tinyexr encoder", path);
#endif
    } else if (ext == ".bmp") {
        ok = stbi_write_bmp(temp_native.c_str(), w, h, 4, image.pixels.data());
    } else if (ext == ".webp") {
        // Lossless WebP preserves every RGBA byte and keeps the alpha channel
        // intact (WebPEncodeLosslessRGBA's exact=0 only rewrites RGB of fully
        // transparent pixels, which the preview already leaves at 0,0,0).
        std::uint8_t* encoded = nullptr;
        const std::size_t encoded_size =
            WebPEncodeLosslessRGBA(image.pixels.data(), w, h, w * 4, &encoded);
        if (encoded_size == 0 || encoded == nullptr) {
            std::error_code remove_ec;
            fs::remove(temp_file, remove_ec);
            return make_error(ErrorCode::IoError, "WebP encode failed", path);
        }
        {
            std::ofstream out(temp_native, std::ios::binary);
            if (!out) {
                WebPFree(encoded);
                std::error_code remove_ec;
                fs::remove(temp_file, remove_ec);
                return make_error(ErrorCode::IoError, "cannot open WebP output for writing", path);
            }
            out.write(reinterpret_cast<const char*>(encoded),
                      static_cast<std::streamsize>(encoded_size));
            WebPFree(encoded);
            if (!out) {
                std::error_code remove_ec;
                fs::remove(temp_file, remove_ec);
                return make_error(ErrorCode::IoError, "WebP write failed", path);
            }
        }
        ok = 1;
    } else {
        return make_error(ErrorCode::Unsupported, "unknown output extension '" + ext + "'", path);
    }

    std::error_code ec;
    if (ok == 0) {
        fs::remove(temp_file, ec);
        return make_error(ErrorCode::IoError, "image encode/write failed", path);
    }
    fs::rename(temp_file, target, ec);
    if (ec) {
        std::error_code remove_ec;
        fs::remove(temp_file, remove_ec);
        return make_error(ErrorCode::IoError, "cannot move the encoded image into place: " +
                                                  ec.message(),
                          path);
    }
    return true;
}

}  // namespace sbp
