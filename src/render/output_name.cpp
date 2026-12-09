// SPDX-License-Identifier: MIT
#include "sbp/render/output_name.hpp"

#include <cctype>
#include <string>
#include <vector>

#include "sbp/core/paths.hpp"

namespace sbp {
namespace {

std::string lowercase(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

bool output_format_from_name(std::string_view name, OutputFormat& out) noexcept {
    std::string_view text = name;
    if (!text.empty() && text.front() == '.') text.remove_prefix(1);
    const std::string lower = lowercase(text);
    if (lower == "png") { out = OutputFormat::Png; return true; }
    if (lower == "jpg" || lower == "jpeg") { out = OutputFormat::Jpeg; return true; }
    if (lower == "exr") { out = OutputFormat::Exr; return true; }
    if (lower == "bmp") { out = OutputFormat::Bmp; return true; }
    if (lower == "webp") { out = OutputFormat::Webp; return true; }
    return false;
}

std::string_view output_format_extension(OutputFormat format) noexcept {
    switch (format) {
        case OutputFormat::Jpeg: return ".jpg";
        case OutputFormat::Exr:  return ".exr";
        case OutputFormat::Bmp:  return ".bmp";
        case OutputFormat::Webp: return ".webp";
        case OutputFormat::Png:  break;
    }
    return ".png";
}

std::string output_stamp(std::string_view tag, std::string_view git_sha) {
    if (tag.empty()) return std::string(git_sha);
    if (git_sha.empty()) return std::string(tag);
    return std::string(tag) + "-" + std::string(git_sha);
}

std::string format_output_name(std::string_view pattern, const OutputNameFields& fields) {
    const std::string native_set =
        utf8_to_native(fields.set_name.empty() ? std::string("material")
                                               : std::string(fields.set_name));
    const std::string native_profile =
        utf8_to_native(fields.profile_id.empty() ? std::string("generic")
                                                 : std::string(fields.profile_id));
    const std::string native_tag = utf8_to_native(std::string(fields.tag));
    const std::string stamp = output_stamp(fields.tag, fields.git_sha);
    const std::string native_stamp = utf8_to_native(stamp);
    const std::string w_text = std::to_string(fields.width);
    const std::string h_text = std::to_string(fields.height);
    const std::string sha_text = std::string(fields.git_sha);

    // Order matters only in that a token's replacement is never re-scanned.
    // {stamp} and {tag}/{git_sha} are all replaced in the same pass below by
    // walking the pattern once, which also avoids partial-token overlap.
    struct Pair { std::string_view key; std::string_view value; };
    const std::vector<Pair> pairs = {
        {"{set_name}", native_set},
        {"{profile}", native_profile},
        {"{w}", w_text},
        {"{h}", h_text},
        {"{tag}", native_tag},
        {"{git_sha}", sha_text},
        {"{stamp}", native_stamp},
        {"{ext}", std::string_view(fields.extension)},
    };

    std::string out;
    out.reserve(pattern.size());
    std::size_t pos = 0;
    while (pos < pattern.size()) {
        bool matched = false;
        for (const auto& pair : pairs) {
            if (pattern.compare(pos, pair.key.size(), pair.key) != 0) continue;
            out.append(pair.value);
            pos += pair.key.size();
            matched = true;
            break;
        }
        if (!matched) out.push_back(pattern[pos++]);
    }
    return out;
}

}  // namespace sbp
