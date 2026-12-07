// SPDX-License-Identifier: MIT
//
// OpenEXR texture decoding.
//
// Poly Haven and most DCC exports ship normal/roughness/displacement maps as
// EXR, frequently with DWAA/DWAB compression, which general-purpose single-header
// decoders (stb/tinyexr) do not handle. OpenEXR itself does, so this translation
// unit is compiled only when OpenEXR is available (SBP_WITH_EXR + find_package).
//
// Implementation notes:
//   - Reads arbitrary channel layouts: RGB(A) or luminance-only Y.
//   - Slice type is FLOAT, so half/float/uint channels are all converted by
//     OpenEXR during readPixels.
//   - Tiled files are supported by reading level 0.

#include "exr_io.hpp"

#include <ImfChannelList.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfInputFile.h>
#include <ImfTileDescription.h>
#include <ImfTiledInputFile.h>
#include <ImathBox.h>

#include <cstddef>
#include <exception>
#include <string>
#include <vector>

namespace sbp::detail {

namespace {

constexpr int kRgba = 4;

}  // namespace

bool load_exr_texture(const std::string& path, Texture2D& out, std::string& error) {
    try {
        Imf::InputFile scanline(path.c_str());
        const Imf::Header& header = scanline.header();
        const Imath::Box2i dw = header.dataWindow();
        const int width = dw.max.x - dw.min.x + 1;
        const int height = dw.max.y - dw.min.y + 1;
        if (width <= 0 || height <= 0) {
            error = "EXR has an empty data window";
            return false;
        }

        const Imf::ChannelList& channels = header.channels();
        const bool has_rgb = channels.findChannel("R") != nullptr &&
                             channels.findChannel("G") != nullptr &&
                             channels.findChannel("B") != nullptr;
        const bool has_y = channels.findChannel("Y") != nullptr;
        const bool has_alpha = channels.findChannel("A") != nullptr;
        if (!has_rgb && !has_y) {
            error = "EXR has neither RGB nor Y channels";
            return false;
        }

        const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        std::vector<float> plane_r(count, 0.0f);
        std::vector<float> plane_g(count, 0.0f);
        std::vector<float> plane_b(count, 0.0f);
        std::vector<float> plane_a(count, 1.0f);

        const std::size_t xstride = sizeof(float);
        const std::size_t ystride = sizeof(float) * static_cast<std::size_t>(width);
        auto base_of = [&](std::vector<float>& plane) {
            // Classic OpenEXR offset idiom: the pointer must refer to address (0,0)
            // of the data window, which may start at a negative coordinate.
            return reinterpret_cast<char*>(plane.data()) -
                   static_cast<std::ptrdiff_t>(dw.min.x) * static_cast<std::ptrdiff_t>(xstride) -
                   static_cast<std::ptrdiff_t>(dw.min.y) * static_cast<std::ptrdiff_t>(ystride);
        };

        Imf::FrameBuffer framebuffer;
        auto add_slice = [&](const char* name, std::vector<float>& plane) {
            framebuffer.insert(name, Imf::Slice(Imf::FLOAT, base_of(plane), xstride, ystride));
        };
        if (has_rgb) {
            add_slice("R", plane_r);
            add_slice("G", plane_g);
            add_slice("B", plane_b);
        } else {
            add_slice("Y", plane_r);
        }
        if (has_alpha) add_slice("A", plane_a);

        if (header.hasTileDescription()) {
            Imf::TiledInputFile tiled(path.c_str());
            tiled.setFrameBuffer(framebuffer);
            tiled.readTiles(0, tiled.numXTiles(0) - 1, 0, tiled.numYTiles(0) - 1, 0);
        } else {
            scanline.setFrameBuffer(framebuffer);
            scanline.readPixels(dw.min.y, dw.max.y);
        }

        out.width = width;
        out.height = height;
        out.source_channels = has_rgb ? (has_alpha ? 4 : 3) : 1;
        out.bit_depth = 32;
        out.data.assign(count * static_cast<std::size_t>(kRgba), 0.0f);

        const bool replicate_luma = !has_rgb;
        for (std::size_t i = 0; i < count; ++i) {
            const float r = plane_r[i];
            const float g = replicate_luma ? r : plane_g[i];
            const float b = replicate_luma ? r : plane_b[i];
            float& alpha = out.data[i * kRgba + 3];
            out.data[i * kRgba + 0] = r;
            out.data[i * kRgba + 1] = g;
            out.data[i * kRgba + 2] = b;
            alpha = plane_a[i];
        }
        return true;
    } catch (const std::exception& e) {
        error = std::string("EXR decode failed: ") + e.what();
        return false;
    } catch (...) {
        error = "EXR decode failed: unknown error";
        return false;
    }
}

}  // namespace sbp::detail
