# Vendored libwebp encoder (1.3.2, encoder-only subset)

Upstream: https://chromium.googlesource.com/webm/libwebp (tag `v1.3.2`).
License: BSD 3-clause, see [LICENSE](LICENSE) (copied from upstream `COPYING`).

Only the lossless **encoder** is needed by `sbp::write_image()`'s `.webp` branch, so this drop contains
the 53 `.c` files that upstream's `Makefile.am` files list for `libwebpencode`, `libwebpdsp`,
`libwebputils` and `libsharpyuv`, plus the 40 internal headers their `#include "..."` closure needs.
Decoder `.c` files, SIMD `.c` files, tools, examples and build scripts are intentionally omitted.

`src/webp/config.h` is a project-authored stub, not an upstream file. Defining `HAVE_CONFIG_H`
(see `CMakeLists.txt`) makes libwebp include it; with no `WEBP_HAVE_SSE2` / `WEBP_HAVE_SSE41`
/ `WEBP_HAVE_NEON` macros it stays on the portable C code path and needs no SIMD objects.
Do not define `WEBP_USE_THREAD` here: the stub build has no threading dependency wired up.

Public API used: `WebPEncodeLosslessRGBA()` and `WebPFree()` from `<webp/encode.h>`.
