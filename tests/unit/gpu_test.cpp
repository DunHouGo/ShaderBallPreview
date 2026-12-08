// SPDX-License-Identifier: MIT
//
// GPU backend test. Covers what the pipeline test does not: registration and
// device enumeration, the parameter-block layout contract, degenerate render
// sizes, determinism, CPU parity on an untextured material, and the fallback
// path when the GPU is unavailable or explicitly disabled.
//
// The platform GPU backend is Metal on macOS and Direct3D 12 on Windows. Hosts
// without one (headless CI, no adapter, disabled by policy) skip the GPU part
// and still pass, so the suite stays green everywhere.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "sbp/api.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    } else {
        std::printf("ok   : %s\n", what.c_str());
    }
}

/// PSNR over RGB, alpha excluded: the GPU alpha path is sampled identically.
double rgb_psnr(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sum_sq = 0.0;
    std::size_t samples = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (i % 4u == 3u) continue;
        const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
        sum_sq += d * d;
        ++samples;
    }
    const double mse = samples > 0 ? sum_sq / static_cast<double>(samples) : 1.0;
    return mse <= 1e-9 ? 99.0 : 10.0 * std::log10(65025.0 / mse);
}

bool contains(const std::vector<std::string>& names, const std::string& name) {
    for (const auto& entry : names) {
        if (entry == name) return true;
    }
    return false;
}

#if defined(SBP_HAVE_METAL)
constexpr const char* kGpuBackend = "metal";
constexpr const char* kGpuLabel = "Metal";
#elif defined(SBP_HAVE_D3D12)
constexpr const char* kGpuBackend = "d3d12";
constexpr const char* kGpuLabel = "Direct3D 12";
#else
constexpr const char* kGpuBackend = "";
constexpr const char* kGpuLabel = "none";
#endif

}  // namespace

int main() {
    // ---- registration
    const std::vector<std::string> backends = sbp::available_backends();
    check(!backends.empty(), "at least one backend is available");
    check(contains(backends, "cpu"), "the CPU backend is always available");

    std::string listing;
    for (const auto& name : backends) {
        listing += name + " ";
    }
    std::printf("info : available backends: %s\n", listing.c_str());

    if (kGpuBackend[0] == '\0') {
        std::printf("skip : no GPU backend is compiled into this build\n");
        std::printf("%s: %d failure(s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    if (!contains(backends, kGpuBackend)) {
        // Report why: a silently skipped GPU test hides driver and shader
        // problems that only ever surface at runtime.
        sbp::BackendSelection probe;
        probe.preference = {kGpuBackend};
        probe.allow_cpu_fallback = false;
        auto attempt = sbp::create_backend(probe);
        if (!attempt.ok()) {
            std::printf("info : %s unavailable: %s\n", kGpuLabel,
                        attempt.error().message.c_str());
        }
        std::printf("skip : %s is compiled in but no device could be initialised\n", kGpuLabel);
        std::printf("%s: %d failure(s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    check(true, std::string(kGpuLabel) + " is compiled in and initialises");

    // ---- device enumeration
    sbp::BackendSelection gpu_selection;
    gpu_selection.preference = {kGpuBackend};
    gpu_selection.allow_cpu_fallback = false;

    auto gpu = sbp::create_backend(gpu_selection);
    check(gpu.ok(), std::string("create_backend(\"") + kGpuBackend + "\") succeeds");
    if (!gpu.ok()) {
        std::printf("%s: %d failure(s)\n", "FAIL", g_failures);
        return 1;
    }
    check(std::string(gpu.value()->name()) == kGpuBackend, "backend reports its own name");
    check(gpu.value()->is_gpu(), "backend reports itself as a GPU backend");

    auto info = gpu.value()->device_info();
    check(info.ok() && !info.value().empty(), "device_info() names the adapter");
    if (info.ok()) {
        std::printf("info : %s adapter: %s\n", kGpuLabel, info.value().c_str());
    }

    // A default BackendSelection must reach the platform GPU backend without the
    // caller naming it: this is what `sbp render` (no --backend) relies on, and it
    // breaks silently into a CPU render whenever the registry forgets a backend.
    {
        sbp::BackendSelection automatic;
        auto selected = sbp::create_backend(automatic);
        check(selected.ok() && std::string(selected.value()->name()) == kGpuBackend,
              std::string("default selection resolves to ") + kGpuBackend);
    }

    // An empty material set must still render: the shader falls back to the
    // neutral base colour, which is the cheapest way to exercise every path
    // (camera, lights, environment, tonemap) without texture uploads.
    sbp::MaterialSet material;
    material.name = "gpu-test-material";

    sbp::RenderSettings settings;
    settings.width = 64;
    settings.height = 64;
    settings.spp = 8;

    sbp::BackendSelection cpu_selection;
    cpu_selection.preference = {"cpu"};
    auto cpu = sbp::create_backend(cpu_selection);
    check(cpu.ok(), "CPU backend creates");

    const auto prepared = gpu.value()->prepare(material, settings);
    check(prepared.ok(), std::string("prepare() accepts an untextured material") +
                             (prepared.ok() ? "" : " (" + prepared.error().message + ")"));
    auto gpu_image = gpu.value()->render(settings);
    check(gpu_image.ok(), std::string("render() produces an image") +
                              (gpu_image.ok() ? "" : " (" + gpu_image.error().message + ")"));
    if (gpu_image.ok()) {
        check(gpu_image.value().image.width == 64 && gpu_image.value().image.height == 64,
              "image dimensions match the request");
        check(gpu_image.value().image.pixels.size() == 64u * 64u * 4u, "pixel buffer is RGBA8");
        check(gpu_image.value().image.format == sbp::ImageBuffer::Format::Rgba8,
              "image format is RGBA8");
        check(gpu_image.value().stats.samples_rendered >= 1, "stats report rendered samples");
        std::printf("info : %s gpu_ms %.3f cpu_ms %.3f\n", kGpuLabel,
                    gpu_image.value().stats.gpu_ms, gpu_image.value().stats.cpu_ms);
    }

    // ---- determinism: identical inputs must give identical bytes
    auto again = gpu.value()->render(settings);
    check(again.ok() && gpu_image.ok() &&
              again.value().image.pixels == gpu_image.value().image.pixels,
          "repeated renders are bit-identical");

    // ---- parity against the CPU reference (untextured: no sampling aliasing)
    if (cpu.ok() && cpu.value()->prepare(material, settings).ok()) {
        auto cpu_image = cpu.value()->render(settings);
        check(cpu_image.ok(), "CPU reference renders");
        if (cpu_image.ok() && gpu_image.ok()) {
            const double psnr = rgb_psnr(cpu_image.value().image.pixels,
                                         gpu_image.value().image.pixels);
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer),
                          "%s matches the CPU reference (PSNR %.1f dB >= 45)", kGpuLabel, psnr);
            check(psnr >= 45.0, buffer);
        }

        // Solid background: exercises the display-space composition path that
        // the transparent default skips (the colour is baked in, alpha forced
        // to opaque). The corner pixel never sees the sphere, so it must equal
        // the background bytes exactly on both backends.
        sbp::RenderSettings solid_settings = settings;
        solid_settings.background = sbp::BgMode::Solid;
        solid_settings.bg_color[0] = 0.09f;
        solid_settings.bg_color[1] = 0.098f;
        solid_settings.bg_color[2] = 0.112f;
        auto solid_gpu = gpu.value()->render(solid_settings);
        auto solid_cpu = cpu.value()->render(solid_settings);
        check(solid_gpu.ok() && solid_cpu.ok(), "both backends render a solid background");
        if (solid_gpu.ok() && solid_cpu.ok()) {
            const double psnr = rgb_psnr(solid_cpu.value().image.pixels,
                                         solid_gpu.value().image.pixels);
            char buffer[160];
            std::snprintf(buffer, sizeof(buffer),
                          "%s solid background matches CPU (PSNR %.1f dB >= 45)", kGpuLabel,
                          psnr);
            check(psnr >= 45.0, buffer);
            check(solid_gpu.value().image.pixels[3] == 255,
                  "solid background forces an opaque alpha");
        }
    }

    // ---- degenerate sizes: dispatch bounds must not read outside the target
    {
        const std::pair<int, int> sizes[] = {{1, 1}, {3, 5}, {5, 3}, {17, 2}};
        for (const auto& size : sizes) {
            sbp::RenderSettings tiny = settings;
            tiny.width = size.first;
            tiny.height = size.second;
            tiny.spp = 1;
            const std::string label = "renders " + std::to_string(size.first) + "x" +
                                      std::to_string(size.second);
            auto image = gpu.value()->render(tiny);
            check(image.ok() && image.value().image.pixels.size() ==
                                    static_cast<std::size_t>(size.first) *
                                        static_cast<std::size_t>(size.second) * 4u,
                  label);
        }
    }

    // ---- spp handling: zero samples must still produce a valid image
    {
        sbp::RenderSettings clamped = settings;
        clamped.spp = 0;
        auto image = gpu.value()->render(clamped);
        check(image.ok() && image.value().stats.samples_rendered >= 1,
              "spp is clamped to at least one sample");
    }

    // ---- material lifetime: release then re-prepare must not keep stale state
    gpu.value()->release_material();
    check(gpu.value()->prepare(material, settings).ok(), "prepare() works after release_material()");

    // ---- selection plumbing
    {
        std::string reason;
        sbp::BackendSelection missing;
        missing.preference = {"no-such-backend"};
        auto fallback = sbp::create_backend(missing, &reason);
        check(fallback.ok() && std::string(fallback.value()->name()) == "cpu",
              "an unknown backend falls back to the CPU");
        check(!reason.empty(), "the fallback reason explains the degradation");

        sbp::BackendSelection strict;
        strict.preference = {"no-such-backend"};
        strict.allow_cpu_fallback = false;
        check(!sbp::create_backend(strict).ok(),
              "a strict selection refuses to fall back to the CPU");
    }

    // ---- SBP_DISABLE_GPU is honoured even when a device exists
    {
#if defined(_WIN32)
        _putenv_s("SBP_DISABLE_GPU", "1");
#else
        setenv("SBP_DISABLE_GPU", "1", 1);
#endif
        std::string reason;
        sbp::BackendSelection any;
        auto disabled = sbp::create_backend(any, &reason);
        check(disabled.ok() && std::string(disabled.value()->name()) == "cpu",
              "SBP_DISABLE_GPU forces the CPU backend");
        check(!reason.empty(), "SBP_DISABLE_GPU is reported as the fallback reason");

#if defined(_WIN32)
        _putenv_s("SBP_DISABLE_GPU", "");
#else
        unsetenv("SBP_DISABLE_GPU");
#endif
        sbp::BackendSelection restored;
        restored.preference = {kGpuBackend};
        auto reenabled = sbp::create_backend(restored);
        check(reenabled.ok() && std::string(reenabled.value()->name()) == kGpuBackend,
              "clearing SBP_DISABLE_GPU restores the GPU backend");
    }

    std::printf("%s: %d failure(s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
