// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "sbp/core/result.hpp"
#include "sbp/pbr/material.hpp"

namespace sbp {

/// Sidecar policy controls whether an existing <name>.pbr.json is trusted.
enum class CachePolicy {
    Prefer,    // read sidecar if present and fingerprint matches (default)
    Refresh,   // ignore sidecar, re-detect, then rewrite it
    Disabled,  // neither read nor write sidecars
};

struct DetectOptions {
    std::vector<std::string> extensions = {".png", ".jpg", ".jpeg", ".tga", ".tif",
                                           ".tiff", ".exr", ".hdr", ".ktx2"};
    int max_depth = 3;                          // directory recursion depth (0 = root only)
    float auto_accept_confidence = 0.85f;       // >= : silent accept
    float review_confidence = 0.60f;            // [review, accept) : accept + warning
    CachePolicy cache = CachePolicy::Prefer;
    bool split_packed_maps = true;              // expand ORM/ARM into roles
    bool ignore_hidden = true;
    std::size_t max_files_per_set = 64;         // soft limit: flags, never truncates
    /// Called once per candidate file with the running count, so a UI can show a
    /// progress bar over a scan that takes seconds on a large library.
    std::function<void(std::size_t files_seen)> on_file;
    /// Polled after every file; returning true abandons the walk with
    /// ErrorCode::Cancelled instead of finishing a scan the user gave up on.
    std::function<bool()> should_stop;
};

struct DetectStats {
    std::size_t files_scanned = 0;
    std::size_t sets_found = 0;
    std::size_t sidecar_hits = 0;
    std::size_t sidecar_misses = 0;
    std::size_t directories_depth_limited = 0;  // dirs skipped because of max_depth
    double elapsed_ms = 0.0;
};

struct DetectReport {
    std::vector<MaterialSet> sets;
    DetectStats stats;
    std::vector<std::string> warnings;
};

/// Stateless, thread-safe detector driven by one vendor-neutral keyword table
/// (`sbp/pbr/name_match.hpp`), so one instance can serve the CLI, the Python
/// wheel and the MCP server concurrently. Names are matched on their own
/// merits: no per-vendor profile decides *whether* a token may match.
class Detector {
public:
    explicit Detector(DetectOptions options = {});

    /// Scan a directory tree and return deduplicated material sets, sorted by name.
    [[nodiscard]] Result<DetectReport> detect_tree(const std::filesystem::path& root) const;

    /// Detect one material set rooted at `dir` (scans the same tree as
    /// detect_tree, honouring max_depth, then prefers the set named like `dir`).
    [[nodiscard]] Result<MaterialSet> detect_set(const std::filesystem::path& dir) const;

    /// Apply a manual override onto an already-detected set (writes sidecar if enabled).
    [[nodiscard]] Result<MaterialSet> override_role(MaterialSet set, TextureRole role,
                                                    const std::string& texture_path) const;

    [[nodiscard]] const DetectOptions& options() const noexcept { return options_; }

private:
    DetectOptions options_;
};

}  // namespace sbp
