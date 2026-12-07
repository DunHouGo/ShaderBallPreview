// SPDX-License-Identifier: MIT
//
// Baseline TIFF texture decoder.
//
// Written by hand rather than pulled in as a dependency: libtiff is ~2 MB of
// code and would break the "single file, no runtime" distribution rule. PBR
// texture sets ship 8/16-bit strips or tiles with one of four compressions, so
// that subset is implemented exactly and everything else is rejected with a
// precise error instead of being mis-decoded.
//
// Reference: TIFF 6.0 specification + TIFF Technical Note 2 (LZW early change)
// and Adobe's Predictor 2 definition.

#include "tiff_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "miniz.h"

namespace sbp::detail {

namespace {

// ------------------------------------------------------------------ primitives

struct Reader {
    const std::vector<std::uint8_t>& bytes;
    bool little = true;

    [[nodiscard]] std::uint16_t u16(std::size_t off) const {
        if (off + 2 > bytes.size()) return 0;
        return little ? static_cast<std::uint16_t>(bytes[off] | (bytes[off + 1] << 8))
                      : static_cast<std::uint16_t>((bytes[off] << 8) | bytes[off + 1]);
    }
    [[nodiscard]] std::uint32_t u32(std::size_t off) const {
        if (off + 4 > bytes.size()) return 0;
        return little ? static_cast<std::uint32_t>(bytes[off]) |
                            (static_cast<std::uint32_t>(bytes[off + 1]) << 8) |
                            (static_cast<std::uint32_t>(bytes[off + 2]) << 16) |
                            (static_cast<std::uint32_t>(bytes[off + 3]) << 24)
                      : (static_cast<std::uint32_t>(bytes[off]) << 24) |
                            (static_cast<std::uint32_t>(bytes[off + 1]) << 16) |
                            (static_cast<std::uint32_t>(bytes[off + 2]) << 8) |
                            static_cast<std::uint32_t>(bytes[off + 3]);
    }
};

struct Entry {
    std::uint16_t tag = 0;
    std::uint16_t type = 0;
    std::uint32_t count = 0;
    std::uint32_t value_field = 0;
    std::size_t value_offset = 0;   // absolute position of the payload
    std::size_t value_size = 0;     // payload size in bytes
};

std::size_t type_size(std::uint16_t type) {
    switch (type) {
        case 1: case 2: case 6: case 7: return 1;   // BYTE / ASCII / SBYTE / UNDEFINED
        case 3: case 8: return 2;                   // SHORT / SSHORT
        case 4: case 9: case 11: return 4;          // LONG / SLONG / FLOAT
        case 5: case 10: case 12: return 8;         // RATIONAL / SRATIONAL / DOUBLE
        default: return 0;
    }
}

/// Reads tag payload as unsigned integers (SHORT / LONG / BYTE are the only
/// types used by the tags this decoder consumes).
bool entry_values(const Reader& r, const Entry& e, std::vector<std::uint32_t>& out) {
    out.clear();
    if (e.count > 0xFFFFu) return false;
    out.reserve(e.count);
    for (std::uint32_t i = 0; i < e.count; ++i) {
        const std::size_t pos = e.value_offset + static_cast<std::size_t>(i) * type_size(e.type);
        if (e.type == 3) {
            if (pos + 2 > r.bytes.size()) return false;
            out.push_back(r.u16(pos));
        } else if (e.type == 4) {
            if (pos + 4 > r.bytes.size()) return false;
            out.push_back(r.u32(pos));
        } else if (e.type == 1) {
            if (pos + 1 > r.bytes.size()) return false;
            out.push_back(r.bytes[pos]);
        } else {
            return false;
        }
    }
    return true;
}

std::uint32_t first_value(const std::vector<std::uint32_t>& v, std::uint32_t fallback) {
    return v.empty() ? fallback : v.front();
}

/// Reads a single-valued tag, returning 0 when the payload is unreadable.
std::uint32_t scalar_value(const Reader& r, const Entry& e) {
    std::vector<std::uint32_t> values;
    if (!entry_values(r, e, values)) return 0;
    return values.empty() ? 0 : values.front();
}

// ------------------------------------------------------------------ structures

struct TiffInfo {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint16_t compression = 1;
    std::uint16_t photometric = 1;
    std::uint16_t samples = 1;
    std::uint16_t planar = 1;
    std::uint16_t predictor = 1;
    std::uint16_t sample_format = 1;
    std::uint32_t bits = 8;
    std::uint32_t rows_per_strip = 0;
    bool tiled = false;
    std::uint32_t tile_width = 0;
    std::uint32_t tile_height = 0;
    bool white_is_zero = false;
    bool has_alpha = false;
    std::vector<std::uint32_t> strip_offsets;
    std::vector<std::uint32_t> strip_bytecounts;
    std::vector<std::uint32_t> tile_offsets;
    std::vector<std::uint32_t> tile_bytecounts;
    std::vector<std::uint16_t> colormap;
};

// ------------------------------------------------------------------ codecs

bool lzw_decode(const std::uint8_t* in, std::size_t in_size, std::size_t expected,
                std::vector<std::uint8_t>& out) {
    constexpr int kClear = 256;
    constexpr int kEoi = 257;
    constexpr int kMaxCodes = 4096;

    std::vector<int> prefix(kMaxCodes, 0);
    std::vector<std::uint8_t> suffix(kMaxCodes, 0);
    out.clear();
    out.reserve(expected);

    int next = 258;
    int width = 9;
    int old_code = -1;
    std::size_t bit_pos = 0;
    std::vector<std::uint8_t> scratch;

    auto read_code = [&](int bits, int& code) {
        if (bit_pos + static_cast<std::size_t>(bits) > in_size * 8u) return false;
        code = 0;
        for (int i = 0; i < bits; ++i) {
            const std::size_t b = bit_pos + static_cast<std::size_t>(i);
            const int bit = (in[b >> 3] >> (7 - static_cast<int>(b & 7u))) & 1;
            code = (code << 1) | bit;
        }
        bit_pos += static_cast<std::size_t>(bits);
        return true;
    };

    auto expand = [&](int code) {
        scratch.clear();
        int guard = 0;
        while (code >= 258 && guard++ < kMaxCodes) {
            scratch.push_back(suffix[static_cast<std::size_t>(code)]);
            code = prefix[static_cast<std::size_t>(code)];
        }
        if (code < 256) scratch.push_back(static_cast<std::uint8_t>(code));
        std::reverse(scratch.begin(), scratch.end());
    };

    for (;;) {
        int code = 0;
        if (!read_code(width, code)) break;
        if (code == kEoi) break;
        if (code == kClear) {
            next = 258;
            width = 9;
            old_code = -1;
            continue;
        }
        if (old_code < 0) {
            if (code > 255) return false;
            out.push_back(static_cast<std::uint8_t>(code));
            old_code = code;
            continue;
        }
        if (code < next) {
            expand(code);
            for (std::uint8_t b : scratch) out.push_back(b);
            if (next < kMaxCodes) {
                prefix[static_cast<std::size_t>(next)] = old_code;
                suffix[static_cast<std::size_t>(next)] =
                    scratch.empty() ? 0 : scratch.front();
                ++next;
            }
        } else if (code == next) {
            // KwKwK case: the code being defined is already being referenced.
            expand(old_code);
            const std::uint8_t first = scratch.empty() ? 0 : scratch.front();
            for (std::uint8_t b : scratch) out.push_back(b);
            out.push_back(first);
            if (next < kMaxCodes) {
                prefix[static_cast<std::size_t>(next)] = old_code;
                suffix[static_cast<std::size_t>(next)] = first;
                ++next;
            }
        } else {
            return false;
        }
        old_code = code;
        // TIFF early change: the code width grows one entry earlier than full.
        if (next == (1 << width) - 1 && width < 12) ++width;

        if (out.size() > expected * 2u + 4096u) return false;
    }

    if (out.size() < expected) return false;
    out.resize(expected);
    return true;
}

bool packbits_decode(const std::uint8_t* in, std::size_t in_size, std::size_t expected,
                     std::vector<std::uint8_t>& out) {
    out.clear();
    out.reserve(expected);
    std::size_t i = 0;
    while (i < in_size && out.size() < expected) {
        const std::int8_t header = static_cast<std::int8_t>(in[i++]);
        if (header >= 0) {
            const std::size_t count = static_cast<std::size_t>(header) + 1u;
            const std::size_t take = std::min(count, in_size - i);
            out.insert(out.end(), in + i, in + i + take);
            i += take;
        } else if (header != -128) {
            if (i >= in_size) break;
            const std::size_t count = static_cast<std::size_t>(1 - header);
            out.insert(out.end(), count, in[i++]);
        }
    }
    return out.size() >= expected;
}

bool inflate_decode(const std::uint8_t* in, std::size_t in_size, std::size_t expected,
                    std::vector<std::uint8_t>& out) {
    out.assign(expected, 0);
    mz_ulong dest_len = static_cast<mz_ulong>(expected);
    const int ret = mz_uncompress(out.data(), &dest_len, in, static_cast<mz_ulong>(in_size));
    if (ret != MZ_OK) return false;
    if (dest_len < expected) out.resize(dest_len);
    return dest_len == expected;
}

/// Predictor 2 (horizontal differencing). Integer samples accumulate per
/// component; IEEE float data is differenced byte-wise per the TIFF spec.
void undo_predictor(std::uint8_t* data, std::size_t rows, std::size_t row_bytes,
                    std::uint32_t bits, std::uint16_t samples, std::uint16_t format) {
    const std::size_t bytes_per_sample = bits / 8u;
    if (bytes_per_sample == 0) return;
    const bool float_samples = format == 3 && bits == 32;
    for (std::size_t row = 0; row < rows; ++row) {
        std::uint8_t* p = data + row * row_bytes;
        if (float_samples) {
            for (std::size_t i = 1; i < row_bytes; ++i) {
                p[i] = static_cast<std::uint8_t>(p[i] + p[i - 1]);
            }
        } else if (bytes_per_sample == 1) {
            for (std::size_t i = static_cast<std::size_t>(samples); i < row_bytes; ++i) {
                p[i] = static_cast<std::uint8_t>(p[i] + p[i - samples]);
            }
        } else if (bytes_per_sample == 2) {
            const std::size_t count = row_bytes / 2u;
            for (std::size_t i = static_cast<std::size_t>(samples); i < count; ++i) {
                const std::uint16_t prev =
                    static_cast<std::uint16_t>(p[(i - samples) * 2u] |
                                               (p[(i - samples) * 2u + 1u] << 8));
                const std::uint16_t cur =
                    static_cast<std::uint16_t>(p[i * 2u] | (p[i * 2u + 1u] << 8));
                const std::uint16_t sum = static_cast<std::uint16_t>(cur + prev);
                p[i * 2u] = static_cast<std::uint8_t>(sum & 0xFFu);
                p[i * 2u + 1u] = static_cast<std::uint8_t>(sum >> 8);
            }
        }
    }
}

// ------------------------------------------------------------------ IFD parsing

bool parse_ifd(const Reader& r, std::size_t ifd_offset, TiffInfo& info, std::string& error) {
    if (ifd_offset + 2 > r.bytes.size()) {
        error = "TIFF IFD offset is outside the file";
        return false;
    }
    const std::uint32_t count = r.u16(ifd_offset);
    const std::size_t entries_pos = ifd_offset + 2;
    if (entries_pos + static_cast<std::size_t>(count) * 12u > r.bytes.size()) {
        error = "TIFF IFD is truncated";
        return false;
    }

    std::vector<std::uint32_t> bits_per_sample;
    std::vector<std::uint32_t> extra_samples;
    std::vector<std::uint32_t> colormap;

    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t pos = entries_pos + static_cast<std::size_t>(i) * 12u;
        Entry e;
        e.tag = r.u16(pos);
        e.type = r.u16(pos + 2);
        e.count = r.u32(pos + 4);
        e.value_field = r.u32(pos + 8);
        const std::size_t unit = type_size(e.type);
        if (unit == 0 || e.count > 1000000u) continue;
        const std::size_t payload = unit * e.count;
        e.value_size = payload;
        e.value_offset = payload <= 4 ? pos + 8 : e.value_field;
        if (e.value_offset + payload > r.bytes.size()) continue;

        switch (e.tag) {
            case 256: info.width = scalar_value(r, e); break;
            case 257: info.height = scalar_value(r, e); break;
            case 258: entry_values(r, e, bits_per_sample); break;
            case 259: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.compression = static_cast<std::uint16_t>(first_value(v, 1));
                break;
            }
            case 262: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.photometric = static_cast<std::uint16_t>(first_value(v, 1));
                break;
            }
            case 273: entry_values(r, e, info.strip_offsets); break;
            case 277: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.samples = static_cast<std::uint16_t>(first_value(v, 1));
                break;
            }
            case 278: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.rows_per_strip = first_value(v, 0);
                break;
            }
            case 279: entry_values(r, e, info.strip_bytecounts); break;
            case 284: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.planar = static_cast<std::uint16_t>(first_value(v, 1));
                break;
            }
            case 317: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.predictor = static_cast<std::uint16_t>(first_value(v, 1));
                break;
            }
            case 320: entry_values(r, e, colormap); break;
            case 322: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.tile_width = first_value(v, 0);
                break;
            }
            case 323: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.tile_height = first_value(v, 0);
                break;
            }
            case 324: entry_values(r, e, info.tile_offsets); break;
            case 325: entry_values(r, e, info.tile_bytecounts); break;
            case 338: entry_values(r, e, extra_samples); break;
            case 339: {
                std::vector<std::uint32_t> v;
                if (entry_values(r, e, v)) info.sample_format = static_cast<std::uint16_t>(first_value(v, 1));
                break;
            }
            default: break;
        }
    }

    info.tiled = !info.tile_offsets.empty();
    if (!bits_per_sample.empty()) {
        info.bits = bits_per_sample.front();
        for (std::uint32_t b : bits_per_sample) {
            if (b != info.bits) {
                error = "TIFF has mixed BitsPerSample values";
                return false;
            }
        }
    }
    info.has_alpha = !extra_samples.empty() ||
                     (info.photometric == 2 && info.samples >= 4) ||
                     (info.photometric <= 1 && info.samples >= 2);
    info.white_is_zero = info.photometric == 0;
    if (!colormap.empty()) {
        info.colormap.resize(colormap.size());
        for (std::size_t i = 0; i < colormap.size(); ++i) {
            info.colormap[i] = static_cast<std::uint16_t>(colormap[i]);
        }
    }
    return true;
}

}  // namespace

bool load_tiff_texture(const std::string& path, Texture2D& out, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open TIFF file";
        return false;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                                    std::istreambuf_iterator<char>());
    if (bytes.size() < 8) {
        error = "TIFF file is too small";
        return false;
    }

    Reader r{bytes, true};
    if (bytes[0] == 'I' && bytes[1] == 'I') {
        r.little = true;
    } else if (bytes[0] == 'M' && bytes[1] == 'M') {
        r.little = false;
    } else {
        error = "not a TIFF file (bad byte-order mark)";
        return false;
    }
    if (r.u16(2) != 42) {
        error = "not a baseline TIFF file (bad magic)";
        return false;
    }

    TiffInfo info;
    if (!parse_ifd(r, r.u32(4), info, error)) return false;

    if (info.width == 0 || info.height == 0) {
        error = "TIFF has no dimensions";
        return false;
    }
    const std::uint64_t pixels =
        static_cast<std::uint64_t>(info.width) * static_cast<std::uint64_t>(info.height);
    if (pixels > (1ull << 28)) {
        error = "TIFF dimensions are implausible";
        return false;
    }
    if (info.planar != 1) {
        error = "TIFF planar (separate-plane) layout is not supported";
        return false;
    }
    if (!(info.photometric <= 2 || info.photometric == 3)) {
        error = "TIFF photometric interpretation is not supported (only grey, RGB and palette)";
        return false;
    }
    if (!(info.compression == 1 || info.compression == 5 || info.compression == 8 ||
          info.compression == 32946 || info.compression == 32773)) {
        error = "TIFF compression is not supported (only none, LZW, Deflate, PackBits)";
        return false;
    }
    if (!(info.sample_format == 1 || info.sample_format == 3)) {
        error = "TIFF sample format is not supported (only unsigned integer and IEEE float)";
        return false;
    }
    if (!(info.bits == 8 || info.bits == 16 || (info.bits == 32 && info.sample_format == 3))) {
        error = "TIFF bit depth is not supported (8/16-bit integer, 32-bit float)";
        return false;
    }
    if (info.samples == 0 || info.samples > 4) {
        error = "TIFF sample count is not supported";
        return false;
    }
    if (info.photometric == 3 && info.bits != 8) {
        error = "palette TIFF must be 8-bit";
        return false;
    }

    out.width = static_cast<int>(info.width);
    out.height = static_cast<int>(info.height);
    out.source_channels = info.samples;
    out.bit_depth = static_cast<int>(info.bits);
    out.data.assign(static_cast<std::size_t>(pixels) * 4u, 0.0f);

    const std::size_t bytes_per_sample = info.bits / 8u;
    const std::size_t samples = info.samples;
    const bool float_samples = info.sample_format == 3;
    const bool big_endian = !r.little;

    // One chunk = one strip or one tile.
    const bool tiled = info.tiled && info.tile_width > 0 && info.tile_height > 0;
    const std::size_t chunk_w = tiled ? info.tile_width : info.width;
    const std::size_t chunk_rows = tiled ? info.tile_height
                                         : (info.rows_per_strip > 0 ? info.rows_per_strip
                                                                    : info.height);
    const std::size_t row_bytes = chunk_w * samples * bytes_per_sample;
    const std::size_t chunk_bytes = row_bytes * chunk_rows;
    if (chunk_bytes == 0 || chunk_bytes > (1ull << 31)) {
        error = "TIFF strip/tile size is implausible";
        return false;
    }

    const std::vector<std::uint32_t>& offsets = tiled ? info.tile_offsets : info.strip_offsets;
    const std::vector<std::uint32_t>& counts =
        tiled ? info.tile_bytecounts : info.strip_bytecounts;
    if (offsets.empty() || counts.size() < offsets.size()) {
        error = "TIFF has no strip or tile data";
        return false;
    }

    const std::size_t tiles_across = tiled ? (info.width + chunk_w - 1) / chunk_w : 1;
    const std::size_t strips = tiled ? offsets.size()
                                     : (info.height + chunk_rows - 1) / chunk_rows;

    std::vector<std::uint8_t> raw;
    std::vector<std::uint8_t> decoded;
    for (std::size_t index = 0; index < strips; ++index) {
        const std::uint32_t off = offsets[index];
        const std::uint32_t len = counts[index];
        if (static_cast<std::size_t>(off) + len > bytes.size()) {
            error = "TIFF strip/tile points outside the file";
            return false;
        }
        const std::uint8_t* src = bytes.data() + off;

        bool ok = false;
        switch (info.compression) {
            case 1: {
                if (len < chunk_bytes) {
                    error = "uncompressed TIFF strip is shorter than expected";
                    return false;
                }
                decoded.assign(src, src + chunk_bytes);
                ok = true;
                break;
            }
            case 5: ok = lzw_decode(src, len, chunk_bytes, decoded); break;
            case 8:
            case 32946: ok = inflate_decode(src, len, chunk_bytes, decoded); break;
            case 32773: ok = packbits_decode(src, len, chunk_bytes, decoded); break;
            default: break;
        }
        if (!ok || decoded.size() < chunk_bytes) {
            error = "TIFF strip/tile decompression failed";
            return false;
        }
        raw.assign(decoded.begin(), decoded.begin() + static_cast<std::ptrdiff_t>(chunk_bytes));

        if (info.predictor == 2) {
            undo_predictor(raw.data(), chunk_rows, row_bytes, info.bits, info.samples,
                           info.sample_format);
        }

        const std::size_t x0 = tiled ? (index % tiles_across) * chunk_w : 0;
        const std::size_t y0 = tiled ? (index / tiles_across) * chunk_rows
                                     : index * chunk_rows;
        if (y0 >= info.height) break;
        const std::size_t rows_here = std::min(chunk_rows, info.height - y0);
        const std::size_t cols_here = std::min(chunk_w, info.width - x0);

        for (std::size_t row = 0; row < rows_here; ++row) {
            const std::uint8_t* p = raw.data() + row * row_bytes;
            float* dst = out.data.data() +
                         ((y0 + row) * static_cast<std::size_t>(info.width) + x0) * 4u;
            for (std::size_t col = 0; col < cols_here; ++col) {
                const std::uint8_t* s = p + col * samples * bytes_per_sample;
                auto load = [&](std::size_t channel) -> float {
                    const std::uint8_t* q = s + channel * bytes_per_sample;
                    if (float_samples) {
                        float v = 0.0f;
                        std::uint32_t bits_le = 0;
                        if (big_endian) {
                            bits_le = (static_cast<std::uint32_t>(q[0]) << 24) |
                                      (static_cast<std::uint32_t>(q[1]) << 16) |
                                      (static_cast<std::uint32_t>(q[2]) << 8) |
                                      static_cast<std::uint32_t>(q[3]);
                        } else {
                            bits_le = static_cast<std::uint32_t>(q[0]) |
                                      (static_cast<std::uint32_t>(q[1]) << 8) |
                                      (static_cast<std::uint32_t>(q[2]) << 16) |
                                      (static_cast<std::uint32_t>(q[3]) << 24);
                        }
                        std::memcpy(&v, &bits_le, sizeof(float));
                        return v;
                    }
                    if (bytes_per_sample == 1) return static_cast<float>(q[0]) / 255.0f;
                    const std::uint16_t v = big_endian
                        ? static_cast<std::uint16_t>((q[0] << 8) | q[1])
                        : static_cast<std::uint16_t>(q[0] | (q[1] << 8));
                    return static_cast<float>(v) / 65535.0f;
                };

                float rch = 0.0f;
                float gch = 0.0f;
                float bch = 0.0f;
                float alpha = 1.0f;
                if (info.photometric == 3) {
                    const std::size_t idx = static_cast<std::size_t>(
                        static_cast<std::uint8_t>(s[0]));
                    const std::size_t entries = info.colormap.size() / 3u;
                    if (idx < entries) {
                        rch = static_cast<float>(info.colormap[idx]) / 65535.0f;
                        gch = static_cast<float>(info.colormap[entries + idx]) / 65535.0f;
                        bch = static_cast<float>(info.colormap[2u * entries + idx]) / 65535.0f;
                    }
                } else if (info.photometric == 2) {
                    rch = load(0);
                    gch = samples > 1 ? load(1) : rch;
                    bch = samples > 2 ? load(2) : rch;
                    if (samples >= 4) alpha = load(3);
                } else {
                    rch = load(0);
                    if (info.white_is_zero) rch = 1.0f - rch;
                    gch = rch;
                    bch = rch;
                    if (samples >= 2) alpha = load(1);
                }
                dst[col * 4u + 0u] = rch;
                dst[col * 4u + 1u] = gch;
                dst[col * 4u + 2u] = bch;
                dst[col * 4u + 3u] = alpha;
            }
        }
    }
    return true;
}

}  // namespace sbp::detail
