// SPDX-License-Identifier: MIT
#pragma once

#include <memory>

#include "sbp/core/result.hpp"
#include "sbp/render/backend.hpp"

namespace sbp {

/// True when a D3D12-capable adapter and the d3d12 runtime are present.
[[nodiscard]] bool d3d12_backend_available();

/// Creates the Direct3D 12 compute backend. Returns GpuUnavailable when no
/// adapter exists or the pipeline cannot be built.
[[nodiscard]] Result<std::unique_ptr<IRenderBackend>> make_d3d12_backend();

}  // namespace sbp
