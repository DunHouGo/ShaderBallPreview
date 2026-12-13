// SPDX-License-Identifier: MIT
#ifndef SBP_CORE_PATHS_HPP
#define SBP_CORE_PATHS_HPP

#include <filesystem>
#include <string>
#include <vector>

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

/// A filesystem path from a UTF-8 label — the inverse of path_utf8().
///
/// The public API spells paths as UTF-8 `std::string`, so every point that turns
/// one back into a path has to come through here. The implicit
/// `std::filesystem::path(const std::string&)` constructor decodes its argument
/// in the ANSI code page on Windows, so a CJK folder name would name a directory
/// that does not exist.
[[nodiscard]] std::filesystem::path path_from_utf8(const std::string& utf8);

/// Native path from a UTF-8 label, for output names built from a template
/// (`{set_name}.png` where the set name came from a CJK folder).
[[nodiscard]] std::string utf8_to_native(const std::string& utf8);

/// Directory of this executable, in UTF-8. Bundled resources live here even
/// when a shortcut or a shell starts the program in another directory.
[[nodiscard]] std::string executable_directory();

/// The process command line as UTF-8 arguments.
///
/// `main(int, char**)` receives argv in the ANSI code page on Windows, so a
/// folder named in Chinese arrives mangled before the program can do anything.
/// This reads the wide command line instead. Empty on platforms whose argv is
/// already UTF-8; callers keep their own argv in that case.
[[nodiscard]] std::vector<std::string> command_line_utf8();

}  // namespace sbp

#endif  // SBP_CORE_PATHS_HPP
