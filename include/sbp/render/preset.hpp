// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "sbp/core/result.hpp"
#include "sbp/render/backend.hpp"

namespace sbp {

/// Preset documents wrap a full RenderSettings snapshot with the metadata a
/// shared file needs (name, description, author, timestamp). The wrapper is the
/// only place where "how it should look" is separated from "who saved it"; the
/// settings payload keeps using the plain settings schema, so a preset can be
/// diffed against `sbp --json` output and hand-edited without surprises.
///
/// Backwards compatibility: a bare RenderSettings document (what the GUI wrote
/// before presets carried metadata) is still accepted and reported as `legacy`.
inline constexpr int kPresetVersion = 1;

/// Where a preset file came from. Ordered by specificity: a later scope wins a
/// name collision, so a preset shipped next to the textures overrides the user's
/// own preset of the same name.
enum class PresetScope : std::uint8_t { Bundled = 0, User = 1, MaterialFolder = 2 };

[[nodiscard]] const char* to_string(PresetScope scope);

struct PresetRoot {
    std::string directory;
    PresetScope scope = PresetScope::User;
};

struct PresetDocument {
    std::string name;          // display name, defaults to the file stem
    std::string description;   // one line, optional
    std::string author;        // optional; stamped from USER when empty on save
    std::string created;       // ISO-8601 UTC, stamped on save when empty
    RenderSettings settings;
    bool legacy = false;       // parsed from a bare RenderSettings document
};

struct PresetInfo {
    std::string id;            // file stem
    std::string name;          // display name (document name, else stem)
    std::string description;
    std::string author;
    std::string created;       // ISO-8601 UTC, empty for legacy files
    std::string path;          // absolute file path
    PresetScope scope = PresetScope::User;
    bool legacy = false;       // plain RenderSettings document, no metadata
    std::string error;         // non-empty when the file could not be parsed
};

/// ~/Library/Application Support/ShaderBallPreview/presets on macOS,
/// %APPDATA%/ShaderBallPreview/presets on Windows,
/// $XDG_CONFIG_HOME/ShaderBallPreview/presets elsewhere.
[[nodiscard]] std::string user_presets_dir();

/// Candidate directories in lookup order: bundled (app-relative), user, then the
/// folders that hold the material being previewed (the library root and the
/// detected set folder — the detector may report a `textures/` subfolder).
/// Nonexistent directories are returned as well, so callers can offer to create
/// them. Only `preset.json` and `*.preset.json` are picked up from those folders,
/// so `.pbr.json` sidecars are never mistaken for looks.
[[nodiscard]] std::vector<PresetRoot> preset_roots(
    const std::string& executable_dir, const std::vector<std::string>& material_dirs = {});

/// Enumerates every readable preset under `roots`. Duplicate names are collapsed
/// by scope (MaterialFolder > User > Bundled). Unreadable files are listed with
/// `error` set instead of being dropped silently.
[[nodiscard]] std::vector<PresetInfo> list_presets(const std::vector<PresetRoot>& roots);

/// Resolves `name` (no extension, searched through `roots`) or an explicit file
/// path to a preset file.
[[nodiscard]] Result<std::string> resolve_preset(const std::string& reference,
                                                 const std::vector<PresetRoot>& roots);

[[nodiscard]] std::string preset_to_json(const PresetDocument& preset);

/// Parses a preset document; `fallback_name` is used when the document carries
/// no name (legacy files, hand-written settings).
[[nodiscard]] Result<PresetDocument> preset_from_json(const std::string& text,
                                                      const std::string& fallback_name = {});

[[nodiscard]] Result<PresetDocument> load_preset_file(const std::string& path);

/// Writes the document atomically (temp file + rename), creating the directory.
[[nodiscard]] Result<bool> save_preset_file(const PresetDocument& preset,
                                            const std::string& path);

/// Normalises a user-typed preset name into a portable file stem: path
/// separators and control characters become '-', leading dots are dropped,
/// length is capped, and empty input becomes "preset".
[[nodiscard]] std::string sanitise_preset_name(const std::string& name);

/// Copies (and normalises) an existing preset/settings file into `directory`.
/// Returns the destination path.
[[nodiscard]] Result<std::string> import_preset_file(const std::string& source,
                                                     const std::string& directory);

}  // namespace sbp
