// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace sbp {

/// Container used for a generated preview. The filename extension stays the
/// single source of truth for write_image(); the enum only selects which one a
/// generated name gets stamped with.
///
/// Appended in order — the numeric values are part of BatchSpec's ABI, so new
/// formats must go at the end.
enum class OutputFormat : std::uint8_t { Png = 0, Jpeg, Exr, Bmp, Webp };

/// Case-insensitive "png" / "jpg" / "jpeg" / "exr" / "bmp" / "webp"; a leading
/// dot is accepted. Returns false for anything else and leaves `out` untouched.
[[nodiscard]] bool output_format_from_name(std::string_view name,
                                           OutputFormat& out) noexcept;

/// ".png" / ".jpg" / ".exr" / ".bmp" / ".webp" — always with a leading dot.
[[nodiscard]] std::string_view output_format_extension(OutputFormat format) noexcept;

/// Values substituted into a filename pattern. Text fields are UTF-8; they are
/// converted to the platform's native narrow encoding before landing in a path.
struct OutputNameFields {
    std::string set_name;
    std::string profile_id;
    std::string tag;          // --tag label (may be empty)
    std::string git_sha;      // --git-sha build revision (may be empty)
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string extension = ".png";
};

/// Expand {set_name} {profile} {w} {h} {tag} {git_sha} {stamp} {ext}.
/// {stamp} joins the non-empty tag and git_sha with '-' (empty when neither).
/// Unknown {tokens} are kept verbatim. Substituted text is never re-scanned,
/// so a tag containing '{' cannot inject another token.
[[nodiscard]] std::string format_output_name(std::string_view pattern,
                                             const OutputNameFields& fields);

/// Join the non-empty {tag, git_sha} with '-'. Exposed so a caller can decide
/// whether a generated default pattern needs a separator at all.
[[nodiscard]] std::string output_stamp(std::string_view tag, std::string_view git_sha);

}  // namespace sbp
