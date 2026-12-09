/* Minimal libwebp configuration for the vendored encoder-only C path.
 *
 * Upstream generates this file from cmake/config.h.in and defines
 * WEBP_HAVE_SSE2 / WEBP_HAVE_SSE41 / WEBP_HAVE_NEON (and friends) there. We
 * intentionally leave all of those undefined: src/dsp/cpu.h only enables the
 * SIMD Init() calls when HAVE_CONFIG_H is defined AND the matching macro is
 * present, so this keeps the build on portable C with no *_sse2.c objects.
 * WEBP_DLL is likewise absent because this is a static library.
 */
#ifndef WEBP_WEBP_CONFIG_H_
#define WEBP_WEBP_CONFIG_H_
#endif  /* WEBP_WEBP_CONFIG_H_ */
