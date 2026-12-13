// SPDX-License-Identifier: MIT
#pragma once

/// Public C++ facade shared by the CLI and desktop applications.

#include <string>
#include <vector>

#include "sbp/batch/batch.hpp"
#include "sbp/core/log.hpp"
#include "sbp/core/result.hpp"
#include "sbp/pbr/detector.hpp"
#include "sbp/pbr/material.hpp"
#include "sbp/pbr/serializer.hpp"
#include "sbp/render/backend.hpp"
#include "sbp/version.hpp"

namespace sbp {

inline constexpr const char* kProjectName = "ShaderBallPreview";

struct VersionInfo {
    std::string version;
    std::string git_sha;
    std::string build_type;
};

[[nodiscard]] VersionInfo version_info();

/// Detect material sets under `root` (no rendering).
[[nodiscard]] Result<DetectReport> detect_folder(const std::string& root,
                                                 const DetectOptions& options = {});

/// Render a single material to `output_path`.
[[nodiscard]] Result<PreviewResult> render_preview(const PreviewRequest& request,
                                                   const BackendSelection& backend = {});

/// Render a batch of material sets.
[[nodiscard]] Result<BatchReport> run_batch(const BatchSpec& spec,
                                            const ProgressCallback& on_progress = {});

}  // namespace sbp
