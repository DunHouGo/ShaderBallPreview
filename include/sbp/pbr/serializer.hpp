// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>
#include <string>

#include "sbp/core/result.hpp"
#include "sbp/pbr/material.hpp"

namespace sbp {

/// Sidecar serialization for MaterialSet.
///
/// File name convention:  <set-name>.pbr.json
/// Schema:                docs/PBR_JSON_SCHEMA.md (schema_version = 1)
///
/// The file stores a fingerprint of every referenced texture (size + mtime +
/// fast hash) so a stale sidecar is detected and re-recognition is triggered
/// instead of trusting outdated data.
struct SerializeOptions {
    bool pretty = true;
    bool write_fingerprints = true;
    bool write_evidence = true;
};

/// Write the sidecar next to the material set (atomic: tmp file + rename).
[[nodiscard]] Result<std::string> write_sidecar(const MaterialSet& set,
                                                const SerializeOptions& options = {});

/// Write to an explicit path.
[[nodiscard]] Result<bool> write_sidecar_to(const MaterialSet& set,
                                            const std::filesystem::path& path,
                                            const SerializeOptions& options = {});

/// Read a sidecar; returns Unsupported when schema_version is newer than this build.
[[nodiscard]] Result<MaterialSet> read_sidecar(const std::filesystem::path& path);

/// True when every texture fingerprint in the sidecar still matches disk state.
[[nodiscard]] Result<bool> sidecar_is_fresh(const MaterialSet& cached);

/// 64-bit fast content fingerprint (xxh3-style) used for freshness checks.
[[nodiscard]] Result<std::uint64_t> file_fingerprint(const std::filesystem::path& path);

}  // namespace sbp
