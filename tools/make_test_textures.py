#!/usr/bin/env python3
"""Generates the committed TIFF/EXR fixtures used by sbp_tiff_tests.

Everything here is written straight from the TIFF 6.0 spec (no libtiff, no PIL),
so the decoder is checked against an independent encoder rather than against
itself. The LZW variant follows TIFF Technical Note 2 (early code-width change).
`lzw8.tiff` is produced by this script's own LZW encoder and therefore only
proves encoder/decoder symmetry. The cross-implementation evidence comes from
`lzw8_sips.tiff` and `lzw_large_sips.tiff`, which macOS `sips` (libtiff)
generates; the large one crosses the 9->10->11 bit code-width boundaries.

Usage: python3 tools/make_test_textures.py [--out tests/data/tiff]
"""
import argparse
import os
import struct
import subprocess
import sys
import zlib

W = 32
H = 32
BIG = 128


def pattern_rgba8():
    px = bytearray()
    for y in range(H):
        for x in range(W):
            r = (x * 8) % 256
            g = (y * 8) % 256
            b = ((x ^ y) * 8) % 256
            a = 255 if (x + y) % 7 else 128
            px += bytes((r, g, b, a))
    return bytes(px)


def big_pattern_rgb8():
    px = bytearray()
    for y in range(BIG):
        for x in range(BIG):
            r = (x * 2 + y) % 256
            g = (x ^ y) % 256
            b = (x * y // 7) % 256
            px += bytes((r, g, b))
    return bytes(px)


def pattern_rgb16():
    px = bytearray()
    for y in range(H):
        for x in range(W):
            r = (x * 2056) % 65536
            g = (y * 2056) % 65536
            b = ((x * y) * 66) % 65536
            px += struct.pack('<HHH', r, g, b)
    return bytes(px)


def pattern_rgb_f32():
    px = bytearray()
    for y in range(H):
        for x in range(W):
            r = ((x * 8) % 256) / 255.0
            g = ((y * 8) % 256) / 255.0
            b = (((x ^ y) * 8) % 256) / 255.0
            px += struct.pack('<fff', r, g, b)
    return bytes(px)


def write_png(path, width, height, pixels, channels=4, bit_depth=8):
    color_type = {1: 0, 3: 2, 4: 6}[channels]
    stride = width * channels * (2 if bit_depth == 16 else 1)
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw += pixels[y * stride:(y + 1) * stride]

    def chunk(tag, payload):
        out = struct.pack('>I', len(payload)) + tag + payload
        out += struct.pack('>I', zlib.crc32(tag + payload) & 0xFFFFFFFF)
        return out

    ihdr = struct.pack('>IIBBBBB', width, height, bit_depth, color_type, 0, 0, 0)
    with open(path, 'wb') as fh:
        fh.write(b'\x89PNG\r\n\x1a\n')
        fh.write(chunk(b'IHDR', ihdr))
        fh.write(chunk(b'IDAT', zlib.compress(bytes(raw), 9)))
        fh.write(chunk(b'IEND', b''))


def write_png16(path, width, height, rgb16_le):
    # PNG stores 16-bit samples big-endian.
    be = bytearray()
    for i in range(0, len(rgb16_le), 2):
        be += bytes((rgb16_le[i + 1], rgb16_le[i]))
    write_png(path, width, height, bytes(be), channels=3, bit_depth=16)


# ----------------------------------------------------------------- TIFF writer

def tiff_header(entries, data, little=True):
    """Builds a single-strip, single-IFD TIFF. `entries` is [(tag, type, values)]."""
    bo = '<' if little else '>'
    header = (b'II' if little else b'MM') + struct.pack(bo + 'HI', 42, 0)
    body = bytearray()
    data_offset = 8 + len(data)  # IFD goes after the strip data
    # Pad strip data to an even boundary so SHORT arrays stay aligned.
    pad = b'\x00' if len(data) % 2 else b''
    body += data + pad
    data_off = 8
    ifd_off = data_offset + len(pad)

    ifd = bytearray()
    packed_entries = []
    extra = bytearray()
    extra_base = ifd_off + 2 + 12 * len(entries) + 4
    for tag, typ, values in sorted(entries, key=lambda e: e[0]):
        if typ == 3:
            payload = b''.join(struct.pack(bo + 'H', v) for v in values)
        elif typ == 4:
            payload = b''.join(struct.pack(bo + 'I', v) for v in values)
        else:
            raise ValueError(f'unsupported type {typ}')
        count = len(values)
        if len(payload) <= 4:
            field = payload + b'\x00' * (4 - len(payload))
        else:
            field = struct.pack(bo + 'I', extra_base + len(extra))
            extra += payload
            if len(extra) % 2:
                extra += b'\x00'
        packed_entries.append(struct.pack(bo + 'HHI', tag, typ, count) + field)

    ifd += struct.pack(bo + 'H', len(packed_entries))
    for e in packed_entries:
        ifd += e
    ifd += struct.pack(bo + 'I', 0)  # no next IFD

    out = bytearray(header)
    out += body
    assert len(out) == data_off + len(data) + len(pad)
    out += ifd
    out += extra
    struct.pack_into(bo + 'I', out, 4, ifd_off)
    # Patch strip offset (tag 273) if present.
    return bytes(out)


def lzw_encode(data):
    clear, eoi = 256, 257
    codes = []
    table = {bytes([i]): i for i in range(256)}
    next_code = 258
    width = 9
    codes.append((clear, width))
    w = b''
    for ch in data:
        wc = w + bytes([ch])
        if wc in table:
            w = wc
        else:
            codes.append((table[w], width))
            table[wc] = next_code
            next_code += 1
            # Early change: widen one code before the table is full.
            if next_code == (1 << width) and width < 12:
                width += 1
            w = bytes([ch])
    if w:
        codes.append((table[w], width))
    codes.append((eoi, width))

    out = bytearray()
    acc = 0
    nbits = 0
    for code, bits in codes:
        acc = (acc << bits) | code
        nbits += bits
        while nbits >= 8:
            nbits -= 8
            out.append((acc >> nbits) & 0xFF)
    if nbits:
        out.append((acc << (8 - nbits)) & 0xFF)
    return bytes(out)


def horizontal_predictor(data, width, height, spp, bps):
    """Applies TIFF Predictor 2 per row, per sample (byte-wise for float)."""
    stride = width * spp * bps
    out = bytearray()
    for y in range(height):
        row = data[y * stride:(y + 1) * stride]
        prev = bytearray(row)
        if bps == 1:
            for i in range(spp, len(row)):
                prev[i] = (row[i] - row[i - spp]) & 0xFF
        elif bps == 2:
            words = len(row) // 2
            orig = [struct.unpack_from('<H', row, i * 2)[0] for i in range(words)]
            # Differencing must read the original row, never the in-place result.
            diffs = list(orig)
            for i in range(spp, words):
                diffs[i] = (orig[i] - orig[i - spp]) & 0xFFFF
            prev = bytearray(b''.join(struct.pack('<H', v) for v in diffs))
        else:
            for i in range(1, len(row)):
                prev[i] = (row[i] - row[i - 1]) & 0xFF
        out += prev
    return bytes(out)


def build_tiff(data, width, height, spp, bps, photometric, compression, predictor,
               sample_format=1, little=True, extra_samples=None):
    bo = '<' if little else '>'
    if predictor == 2:
        payload = horizontal_predictor(data, width, height, spp, bps // 8)
    else:
        payload = data
    if compression == 1:
        strip = payload
        comp_tag = 1
    elif compression == 8:
        strip = zlib.compress(payload, 9)
        comp_tag = 8
    elif compression == 5:
        strip = lzw_encode(payload)
        comp_tag = 5
    else:
        raise ValueError(compression)

    entries = [
        (256, 4, [width]),
        (257, 4, [height]),
        (258, 3, [bps] * spp),
        (259, 3, [comp_tag]),
        (262, 3, [photometric]),
        (273, 4, [8]),                 # strip offset: data starts at byte 8
        (277, 3, [spp]),
        (278, 4, [height]),            # one strip
        (279, 4, [len(strip)]),
        (284, 3, [1]),                 # chunky
        (339, 3, [sample_format]),
    ]
    if predictor != 1:
        entries.append((317, 3, [predictor]))
    if extra_samples:
        entries.append((338, 3, extra_samples))
    return tiff_header(entries, strip, little=little)


def build_tiled_tiff(data, width, height, spp, tile=16, little=True):
    """Uncompressed, tiled (TileWidth == TileLength == 16), predictor 1."""
    bo = '<' if little else '>'
    across = (width + tile - 1) // tile
    down = (height + tile - 1) // tile
    tile_bytes = tile * tile * spp
    strips = []
    for ty in range(down):
        for tx in range(across):
            buf = bytearray(tile_bytes)
            for row in range(tile):
                y = ty * tile + row
                if y >= height:
                    break
                for col in range(tile):
                    x = tx * tile + col
                    if x >= width:
                        continue
                    src = (y * width + x) * spp
                    dst = (row * tile + col) * spp
                    buf[dst:dst + spp] = data[src:src + spp]
            strips.append(bytes(buf))
    offsets = []
    blob = b''
    base = 8
    for s in strips:
        offsets.append(base + len(blob))
        blob += s
    entries = [
        (256, 4, [width]),
        (257, 4, [height]),
        (258, 3, [8] * spp),
        (259, 3, [1]),
        (262, 3, [2]),
        (277, 3, [spp]),
        (284, 3, [1]),
        (322, 3, [tile]),
        (323, 3, [tile]),
        (324, 4, offsets),
        (325, 4, [len(s) for s in strips]),
        (339, 3, [1]),
    ]
    return tiff_header(entries, blob, little=little)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default='tests/data/tiff')
    args = ap.parse_args()
    out_dir = args.out
    os.makedirs(out_dir, exist_ok=True)

    rgba8 = pattern_rgba8()
    rgb16 = pattern_rgb16()
    rgbf = pattern_rgb_f32()

    write_png(os.path.join(out_dir, 'pattern.png'), W, H, rgba8, channels=4)
    write_png16(os.path.join(out_dir, 'pattern16.png'), W, H, rgb16)
    write_png(os.path.join(out_dir, 'pattern_big.png'), BIG, BIG, big_pattern_rgb8(), channels=3)

    fixtures = {
        'raw8.tiff': build_tiff(rgba8, W, H, 4, 8, 2, 1, 1, extra_samples=[2]),
        'deflate8.tiff': build_tiff(rgba8, W, H, 4, 8, 2, 8, 2, extra_samples=[2]),
        'lzw8.tiff': build_tiff(rgba8, W, H, 4, 8, 2, 5, 2, extra_samples=[2]),
        'lzw8_be.tiff': build_tiff(rgba8, W, H, 4, 8, 2, 5, 1, little=False),
        'tiled8.tiff': build_tiled_tiff(
            bytes(b''.join(rgba8[i:i + 4] for i in range(0, len(rgba8), 4))), W, H, 4),
        'raw16.tiff': build_tiff(rgb16, W, H, 3, 16, 2, 1, 2),
        'float32.tiff': build_tiff(rgbf, W, H, 3, 32, 2, 8, 1, sample_format=3),
    }
    for name, blob in fixtures.items():
        with open(os.path.join(out_dir, name), 'wb') as fh:
            fh.write(blob)
        print(f'{name}: {len(blob)} bytes')

    # Third-party LZW (macOS libtiff via sips) for a cross-implementation check.
    sips = '/usr/bin/sips'
    if os.path.exists(sips):
        r = subprocess.run([sips, '-s', 'format', 'tiff', '-s', 'formatOptions', 'lzw',
                            os.path.join(out_dir, 'pattern.png'),
                            '--out', os.path.join(out_dir, 'lzw8_sips.tiff')],
                           capture_output=True, text=True)
        if r.returncode == 0:
            print('lzw8_sips.tiff: written by sips')
        else:
            print('sips failed:', r.stderr.strip(), file=sys.stderr)
        r = subprocess.run([sips, '-s', 'format', 'tiff', '-s', 'formatOptions', 'lzw',
                            os.path.join(out_dir, 'pattern_big.png'),
                            '--out', os.path.join(out_dir, 'lzw_large_sips.tiff')],
                           capture_output=True, text=True)
        if r.returncode == 0:
            print('lzw_large_sips.tiff: written by sips (code width 9->10->11)')
        else:
            print('sips (large) failed:', r.stderr.strip(), file=sys.stderr)
    else:
        print('skip: sips not available (lzw8_sips.tiff not regenerated)')


if __name__ == '__main__':
    main()
