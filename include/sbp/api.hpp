// SPDX-License-Identifier: MIT
#pragma once

/// Public C++ facade. This is the only header a third-party consumer needs.
/// The same surface is mirrored 1:1 by the Python binding and the MCP tools,
/// so behaviour cannot drift between the three entry points.

#include <string>
#include <vector>

#include "sbp/batch/batch.hpp"
#include "sbp/core/log.hpp"
#include "sbp/core/result.hpp"
#include "sbp/pbr/detector.hpp"
#include "sbp/pbr/material.hpp"
#include "sbp/pbr/serializer.hpp"
#include "sbp/render/backend.hpp"

namespace sbp {

inline constexpr const char* kVersion = "0.0.1";
inline constexpr const char* kProjectName = "ShaderBallPreview";

struct VersionInfo {
    std::string version;
    std::string git_sha;
    std::string build_type;
};

[[nodiscard]] VersionInfo version_info();

/// Detect material sets under `root` (no rendering). Exposed as MCP `detect_materials`.
[[nodiscard]] Result<DetectReport> detect_folder(const std::string& root,
                                                 const DetectOptions& options = {});

/// Render a single material to `output_path`. Exposed as MCP `render_preview`.
[[nodiscard]] Result<PreviewResult> render_preview(const PreviewRequest& request,
                                                   const BackendSelection& backend = {});

/// Batch render. Exposed as MCP `batch_render` and Python `sbp.render_many`.
[[nodiscard]] Result<BatchReport> run_batch(const BatchSpec& spec,
                                            const ProgressCallback& on_progress = {});

}  // namespace sbp
