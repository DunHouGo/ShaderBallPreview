// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "sbp/core/result.hpp"
#include "sbp/pbr/material.hpp"
#include "sbp/render/backend.hpp"
#include "sbp/render/output_name.hpp"

namespace sbp {

struct BatchSpec {
    std::vector<MaterialSet> materials;
    RenderSettings settings;
    std::string output_dir;
    // Tokens: {set_name} {profile} {w} {h} {tag} {git_sha} {stamp} {ext}.
    // {ext} keeps the default name byte-identical to the historical .png one
    // while letting --format switch containers without editing the pattern.
    std::string filename_pattern = "{set_name}_{w}x{h}{ext}";
    OutputFormat format = OutputFormat::Png;
    int jpeg_quality = 92;
    std::string tag;              // free-form label stamped into generated names
    std::string git_sha;          // build revision stamped into generated names
    std::uint32_t workers = 0;        // 0 = hardware_concurrency() clamped to 4
    std::size_t max_in_flight = 2;    // backends alive at once (VRAM guard)
    bool skip_existing = true;        // resume-friendly batch runs
    bool continue_on_error = true;
    BackendSelection backend;
};

struct BatchItemResult {
    std::string set_id;
    std::string set_name;
    std::string output_path;
    bool ok = false;
    bool skipped = false;
    double elapsed_ms = 0.0;
    RenderStats stats;
    Error error;                      // valid when !ok
};

struct BatchReport {
    std::vector<BatchItemResult> items;
    /// Non-fatal issues: output-name collisions resolved with a suffix, etc.
    std::vector<std::string> warnings;
    std::size_t succeeded = 0;
    std::size_t failed = 0;
    std::size_t skipped = 0;
    double total_ms = 0.0;
    double throughput_per_s = 0.0;
    std::uint64_t peak_rss_bytes = 0;
    std::uint64_t peak_vram_bytes = 0;
};

using ProgressCallback = std::function<void(std::size_t done, std::size_t total,
                                            const BatchItemResult& item)>;

/// Fan-out batch renderer. Guarantees: every material produces exactly one
/// BatchItemResult; a failing material never cancels the run.
class BatchEngine {
public:
    explicit BatchEngine(BatchSpec spec);
    [[nodiscard]] Result<BatchReport> run(const ProgressCallback& on_progress = {}) const;
    [[nodiscard]] const BatchSpec& spec() const noexcept { return spec_; }

private:
    BatchSpec spec_;
};

}  // namespace sbp
