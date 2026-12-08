// SPDX-License-Identifier: MIT
//
// Backend registry.
//
// GPU backends (Metal on macOS, Direct3D 12 on Windows, Vulkan/MoltenVK when
// wired) are scheduled; the CPU backend is always present so the tool, CI and
// the MCP server can always produce an image.
// Selection semantics:
//   - preference is probed in order; entries that are not compiled in are skipped
//   - a compiled GPU that fails to initialise does not abort the selection:
//     the next preference (ultimately CPU) is tried, and the reason is reported
//   - "cpu" is instantiated when encountered, or as the last-resort fallback
//     when allow_cpu_fallback is set

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "sbp/core/log.hpp"
#include "sbp/render/backend.hpp"

#if defined(SBP_HAVE_METAL)
#include "metal_backend.hpp"
#endif
#if defined(SBP_HAVE_D3D12)
#include "d3d12_backend.hpp"
#endif

namespace sbp {

// Implemented in cpu_backend.cpp.
std::unique_ptr<IRenderBackend> make_cpu_backend();

namespace {

/// CI machines and servers without a usable device can force the CPU path with
/// SBP_DISABLE_GPU=1; the selection then reports a fallback reason (G4/A8).
bool gpu_disabled_by_env() {
    const char* value = std::getenv("SBP_DISABLE_GPU");
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

bool gpu_backend_compiled(const std::string& name) {
#if defined(SBP_HAVE_METAL)
    if (name == "metal") return metal_backend_available();
#endif
#if defined(SBP_HAVE_D3D12)
    if (name == "d3d12") return d3d12_backend_available();
#endif
    // Vulkan (Windows/macOS via MoltenVK) registers its factory here in M2.3.
    (void)name;
    return false;
}

Result<std::unique_ptr<IRenderBackend>> make_gpu_backend(const std::string& name) {
#if defined(SBP_HAVE_METAL)
    if (name == "metal") return make_metal_backend();
#endif
#if defined(SBP_HAVE_D3D12)
    if (name == "d3d12") return make_d3d12_backend();
#endif
    (void)name;
    return make_error(ErrorCode::GpuUnavailable, "backend has no factory", name);
}

}  // namespace

std::vector<std::string> available_backends() {
    std::vector<std::string> names;
    if (gpu_backend_compiled("vulkan")) names.emplace_back("vulkan");
    if (gpu_backend_compiled("metal")) names.emplace_back("metal");
    if (gpu_backend_compiled("d3d12")) names.emplace_back("d3d12");
    names.emplace_back("cpu");
    return names;
}

Result<std::unique_ptr<IRenderBackend>> create_backend(const BackendSelection& selection,
                                                       std::string* fallback_reason) {
    if (fallback_reason != nullptr) fallback_reason->clear();

    std::vector<std::string> preference = selection.preference;
    // Names that are not compiled in are skipped cheaply, so one default list
    // covers every platform: Metal on macOS, D3D12 on Windows, CPU anywhere.
    if (preference.empty()) preference = {"vulkan", "metal", "d3d12", "cpu"};

    std::string failure;
    for (const auto& name : preference) {
        if (name == "cpu") {
            if (fallback_reason != nullptr) *fallback_reason = failure;
            return std::unique_ptr<IRenderBackend>(make_cpu_backend());
        }
        if (gpu_disabled_by_env()) {
            if (failure.empty()) {
                failure = "GPU backends are disabled by SBP_DISABLE_GPU";
            }
            continue;
        }
        if (!gpu_backend_compiled(name)) {
            if (failure.empty()) {
                failure = "backend '" + name + "' is not compiled in this build";
            }
            continue;
        }
        auto backend = make_gpu_backend(name);
        if (backend.ok()) return backend;
        SBP_WARN(std::string("backend '") + name + "' failed to initialise: " +
                 backend.error().message);
        if (failure.empty()) {
            failure = name + " backend unavailable: " + backend.error().message;
        }
    }

    if (selection.allow_cpu_fallback) {
        if (fallback_reason != nullptr) *fallback_reason = failure;
        return std::unique_ptr<IRenderBackend>(make_cpu_backend());
    }
    return make_error(ErrorCode::GpuUnavailable,
                      failure.empty() ? "requested GPU backend is not available in this build"
                                      : failure,
                      preference.empty() ? std::string() : preference.front());
}

}  // namespace sbp
