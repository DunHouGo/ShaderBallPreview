#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate a neutral studio equirectangular environment map (PNG, 1024x512).

Used by the examples and the lighting tests so the repository ships a small,
license-free HDR-ish environment without pulling a multi-megabyte EXR.

Layout mirrors the analytic rig: a warm key softbox, a cool fill, a rim light
and a dim vertical gradient. Values are sRGB-encoded 8-bit; the renderer decodes
them to linear and can scale with --env-intensity.
"""

import math
import struct
import zlib

W, H = 1024, 512
KEY = (40.0, 35.0, 0.55, 1.00)     # azimuth, elevation, angular radius, gain
FILL = (220.0, 12.0, 0.85, 0.28)
RIM = (130.0, 8.0, 0.45, 0.35)


def dir_from_uv(u, v):
    phi = (u - 0.5) * 2.0 * math.pi
    theta = v * math.pi
    return (math.sin(theta) * math.cos(phi),
            math.cos(theta),
            math.sin(theta) * math.sin(phi))


def dir_from_angles(az_deg, el_deg):
    az = math.radians(az_deg)
    el = math.radians(el_deg)
    return (math.cos(el) * math.cos(az), math.sin(el), math.cos(el) * math.sin(az))


def angle(a, b):
    dot = max(-1.0, min(1.0, sum(x * y for x, y in zip(a, b))))
    return math.acos(dot)


KEY_DIR = dir_from_angles(KEY[0], KEY[1])
FILL_DIR = dir_from_angles(FILL[0], FILL[1])
RIM_DIR = dir_from_angles(RIM[0], RIM[1])


def srgb(x):
    x = max(0.0, min(1.0, x))
    return 12.92 * x if x <= 0.0031308 else 1.055 * (x ** (1 / 2.4)) - 0.055


def pixel(u, v):
    d = dir_from_uv(u, v)
    sky = 0.020 + 0.115 * max(0.0, d[1]) ** 0.8          # dim vertical gradient
    colour = [sky * 1.0, sky * 1.02, sky * 1.12]

    for (direction, radius, gain, tint) in (
        (KEY_DIR, KEY[2], KEY[3], (1.00, 0.96, 0.90)),
        (FILL_DIR, FILL[2], FILL[3], (0.72, 0.82, 1.00)),
        (RIM_DIR, RIM[2], RIM[3], (1.00, 0.86, 0.72)),
    ):
        a = angle(d, direction) / radius
        if a < 3.0:
            falloff = math.exp(-a * a)
            # Soften the edge so the prefiltered chain does not streak.
            for i in range(3):
                colour[i] += tint[i] * gain * falloff

    return tuple(srgb(c) for c in colour)


def write_png(path, width, height, rgb_rows):
    raw = b"".join(b"\x00" + row for row in rgb_rows)

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", header))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


def main():
    rows = []
    for y in range(H):
        v = (y + 0.5) / H
        row = bytearray()
        for x in range(W):
            u = (x + 0.5) / W
            r, g, b = pixel(u, v)
            row += bytes((int(r * 255 + 0.5), int(g * 255 + 0.5), int(b * 255 + 0.5)))
        rows.append(bytes(row))
    write_png("assets/envmaps/studio_equirect.png", W, H, rows)
    print("wrote assets/envmaps/studio_equirect.png")


if __name__ == "__main__":
    main()
