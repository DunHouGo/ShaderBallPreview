// SPDX-License-Identifier: MIT
//
// Generated preview names are the user-facing "which commit/which format is
// this?" handle, so the token expansion and format round-trip get their own
// test. Kept free of filesystem writes.

#include <cstdio>
#include <string>

#include "sbp/render/output_name.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    } else {
        std::printf("ok   : %s\n", what.c_str());
    }
}

void expect_equal(const std::string& got, const std::string& want, const std::string& what) {
    check(got == want, what + " (got '" + got + "', want '" + want + "')");
}

}  // namespace

int main() {
    using sbp::OutputFormat;

    // Format name parsing: leading dot and mixed case are accepted.
    OutputFormat format = OutputFormat::Png;
    check(sbp::output_format_from_name(".WEBP", format) && format == OutputFormat::Webp,
          "parse .WEBP");
    check(sbp::output_format_from_name("JPEG", format) && format == OutputFormat::Jpeg,
          "parse JPEG");
    check(sbp::output_format_from_name("jpg", format) && format == OutputFormat::Jpeg,
          "parse jpg");
    check(sbp::output_format_from_name("bmp", format) && format == OutputFormat::Bmp,
          "parse bmp");
    const OutputFormat before = format;
    check(!sbp::output_format_from_name("tiff", format) && format == before,
          "reject unknown format without touching out");

    expect_equal(std::string(sbp::output_format_extension(OutputFormat::Png)), ".png",
                 "png extension");
    expect_equal(std::string(sbp::output_format_extension(OutputFormat::Jpeg)), ".jpg",
                 "jpeg extension");
    expect_equal(std::string(sbp::output_format_extension(OutputFormat::Exr)), ".exr",
                 "exr extension");
    expect_equal(std::string(sbp::output_format_extension(OutputFormat::Bmp)), ".bmp",
                 "bmp extension");
    expect_equal(std::string(sbp::output_format_extension(OutputFormat::Webp)), ".webp",
                 "webp extension");

    expect_equal(sbp::output_stamp("", ""), "", "empty stamp");
    expect_equal(sbp::output_stamp("draft", ""), "draft", "tag-only stamp");
    expect_equal(sbp::output_stamp("", "679007c"), "679007c", "sha-only stamp");
    expect_equal(sbp::output_stamp("draft", "679007c"), "draft-679007c", "joined stamp");

    sbp::OutputNameFields fields;
    fields.set_name = "SOIL_06";
    fields.profile_id = "polyhaven";
    fields.tag = "draft";
    fields.git_sha = "679007c";
    fields.width = 512;
    fields.height = 256;
    fields.extension = ".webp";

    expect_equal(sbp::format_output_name("{set_name}{ext}", fields), "SOIL_06.webp",
                 "render default pattern");
    expect_equal(sbp::format_output_name("{set_name}_{w}x{h}{ext}", fields),
                 "SOIL_06_512x256.webp", "batch default pattern");
    expect_equal(sbp::format_output_name("{set_name}_{stamp}{ext}", fields),
                 "SOIL_06_draft-679007c.webp", "stamp token");
    expect_equal(sbp::format_output_name("{stamp}_{set_name}_{profile}_{tag}_{git_sha}{ext}",
                                         fields),
                 "draft-679007c_SOIL_06_polyhaven_draft_679007c.webp", "all tokens");

    // Substituted text is never re-scanned.
    sbp::OutputNameFields tricky = fields;
    tricky.tag = "{git_sha}";
    expect_equal(sbp::format_output_name("{set_name}_{tag}{ext}", tricky),
                 "SOIL_06_{git_sha}.webp", "literal tag is not re-expanded");

    // Unknown tokens survive verbatim.
    expect_equal(sbp::format_output_name("{unknown}_{w}", fields), "{unknown}_512",
                 "unknown token preserved");

    std::printf("\n%s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
