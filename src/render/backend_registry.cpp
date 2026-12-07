// SPDX-License-Identifier: MIT
//
// Backend registry.
//
// GPU backends (Vulkan/MoltenVK, Metal) are scheduled; the CPU backend is always
// present so the tool, CI and the MCP server can always produce an image.
// Selection semantics:
//   - preference is probed in order; absent entries are skipped
//   - "cpu" is only instantiated when encountered in the preference list
//   - an explicitly requested GPU that is not compiled in yields GpuUnavailable

#include <string>
#include <vector>

#include "sbp/core/log.hpp"
#include "sbp/render/backend.hpp"

namespace sbp {

// Implemented in cpu_backend.cpp.
std::unique_ptr<IRenderBackend> make_cpu_backend();

namespace {

bool gpu_backend_compiled(const std::string& name) {
    // M2: Vulkan (Windows/macOS via MoltenVK) and Metal register their factories here.
    (void)name;
    return false;
}

}  // namespace

std::vector<std::string> available_backends() {
    std::vector<std::string> names;
    if (gpu_backend_compiled("vulkan")) names.emplace_back("vulkan");
    if (gpu_backend_compiled("metal")) names.emplace_back("metal");
    names.emplace_back("cpu");
    return names;
}

Result<std::unique_ptr<IRenderBackend>> create_backend(const BackendSelection& selection) {
    std::vector<std::string> preference = selection.preference;
    if (preference.empty()) preference = {"vulkan", "metal", "cpu"};

    for (const auto& name : preference) {
        if (name == "cpu") {
            return std::unique_ptr<IRenderBackend>(make_cpu_backend());
        }
        if (gpu_backend_compiled(name)) {
            // M2 attaches the real constructor here.
            SBP_WARN("backend '" + name + "' is compiled but has no factory yet; skipping");
        }
    }

    if (selection.allow_cpu_fallback && preference.back() != "cpu") {
        return std::unique_ptr<IRenderBackend>(make_cpu_backend());
    }
    return make_error(ErrorCode::GpuUnavailable,
                      "requested GPU backend is not available in this build",
                      preference.empty() ? std::string() : preference.front());
}

}  // namespace sbp
