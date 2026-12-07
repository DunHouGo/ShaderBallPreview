// SPDX-License-Identifier: MIT
//
// M0 placeholder backend registry. Reports the compiled-in backend set.
// The Vulkan backend (M2) replaces this file; the CLI contract stays identical.

#include <string>
#include <vector>

#include "sbp/render/backend.hpp"

namespace sbp {

std::vector<std::string> available_backends() {
    // M0: no GPU backend is linked yet. Keep the CPU entry so 'sbp backends'
    // never returns an empty list and scripts can branch on it early.
    return {"cpu"};
}

Result<std::unique_ptr<IRenderBackend>> create_backend(const BackendSelection& selection) {
    (void)selection;
    return make_error(ErrorCode::Unsupported,
                      "no render backend linked in this build (scheduled for M2)",
                      "create_backend");
}

}  // namespace sbp
