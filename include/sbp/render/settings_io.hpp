// SPDX-License-Identifier: MIT
#pragma once

#include <string>

#include "sbp/core/result.hpp"
#include "sbp/render/backend.hpp"

namespace sbp {

/// JSON (de)serialisation of RenderSettings. Used by the GUI presets, and by the
/// MCP/Python entry points in M4 so all three surfaces share one schema.
///
/// The schema is intentionally flat and fully optional on read: missing fields
/// keep the struct default, unknown fields are ignored, and out-of-range values
/// are clamped to the same domain the CLI enforces.
[[nodiscard]] std::string settings_to_json(const RenderSettings& settings);

/// Parses a settings document. Returns ParseError with a reason for malformed
/// JSON, and InvalidArgument for values that cannot be represented.
[[nodiscard]] Result<RenderSettings> settings_from_json(const std::string& text);

/// Writes the settings document atomically (temp file + rename).
[[nodiscard]] Result<bool> save_settings_file(const RenderSettings& settings,
                                             const std::string& path);

[[nodiscard]] Result<RenderSettings> load_settings_file(const std::string& path);

/// Field-wise equality, used by the GUI to detect edits (and by the preset panel
/// to show "modified"). Exact float comparison is intentional: any slider move
/// that changes the stored value must re-render.
[[nodiscard]] bool settings_equal(const RenderSettings& a, const RenderSettings& b);

}  // namespace sbp
