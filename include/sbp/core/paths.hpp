// SPDX-License-Identifier: MIT
#ifndef SBP_CORE_PATHS_HPP
#define SBP_CORE_PATHS_HPP

#include <filesystem>
#include <string>

namespace sbp {

/// Portable spelling of a path: UTF-8 on every platform.
///
/// Every label that leaves the library (set names, map names, warnings, JSON)
/// goes through this, so a Chinese asset folder reads the same on Windows as on
/// macOS. `std::filesystem::path::string()` cannot be used for that: on Windows
/// it returns the ANSI code page, which is neither UTF-8 nor portable.
[[nodiscard]] std::string path_utf8(const std::filesystem::path& path);

/// The bytes `std::ifstream` / `std::ofstream` want for this platform.
///
/// The standard streams take a narrow path, which Microsoft's CRT interprets in
/// the ANSI code page, so file I/O must not be handed UTF-8.
[[nodiscard]] std::string path_native(const std::filesystem::path& path);

/// Native path from a UTF-8 label, for output names built from a template
/// (`{set_name}.png` where the set name came from a CJK folder).
[[nodiscard]] std::string utf8_to_native(const std::string& utf8);

}  // namespace sbp

#endif  // SBP_CORE_PATHS_HPP
