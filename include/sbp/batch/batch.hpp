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
    std::string filename_pattern = "{set_name}_preview{ext}";
    OutputFormat format = OutputFormat::Png;
    int jpeg_quality = 92;
    std::string tag;              // free-form label stamped into generated names
    std::string git_sha;          // build revision stamped into generated names
    std::uint32_t workers = 0;        // 0 = hardware_concurrency() clamped to 4
    std::size_t max_in_flight = 2;    // backends alive at once (VRAM guard)
    bool skip_existing = true;        // resume-friendly batch runs
    bool continue_on_error = true;
    /// Write each preview next to the material it belongs to (`source_dir`)
    /// instead of into `output_dir`, which is then ignored and may stay empty.
    /// A library that keeps its .pbr.json bundles together stays self-contained.
    bool output_beside_material = false;
    // Polled before each item is picked up. Returning true stops scheduling new
    // items; items already handed to a worker still finish and report. Lets an
    // interactive caller (the editor) cancel without killing the pool.
    std::function<bool()> should_stop;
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
    /// Subset of `failed`: entries never attempted because the run stopped.
    std::size_t cancelled = 0;
    double total_ms = 0.0;
    double throughput_per_s = 0.0;
    std::uint64_t peak_rss_bytes = 0;
    std::uint64_t peak_vram_bytes = 0;
};

using ProgressCallback = std::function<void(std::size_t done, std::size_t total,
                                            const BatchItemResult& item)>;

/// Fan-out batch renderer. Guarantees: every material produces exactly one
/// BatchItemResult; a failing material never cancels the run unless
/// continue_on_error is false, and entries left unscheduled by an early stop
/// are reported as Cancelled rather than dropped.
class BatchEngine {
public:
    explicit BatchEngine(BatchSpec spec);
    [[nodiscard]] Result<BatchReport> run(const ProgressCallback& on_progress = {}) const;
    [[nodiscard]] const BatchSpec& spec() const noexcept { return spec_; }

private:
    BatchSpec spec_;
};

}  // namespace sbp
