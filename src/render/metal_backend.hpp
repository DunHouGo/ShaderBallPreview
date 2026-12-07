// SPDX-License-Identifier: MIT
#pragma once

#include <memory>

#include "sbp/core/result.hpp"
#include "sbp/render/backend.hpp"

namespace sbp {

/// True when a Metal device is present and the backend was compiled in.
[[nodiscard]] bool metal_backend_available();

/// Creates the Metal compute backend. Returns GpuUnavailable when no device
/// exists or the shader pipeline cannot be built.
[[nodiscard]] Result<std::unique_ptr<IRenderBackend>> make_metal_backend();

}  // namespace sbp
