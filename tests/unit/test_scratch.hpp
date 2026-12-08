// SPDX-License-Identifier: MIT
#pragma once

// Scratch paths for the unit tests.
//
// Several suites materialise stub texture sets, sidecars and images on disk.
// `std::filesystem::temp_directory_path()` is the natural home for that, but it
// is not always writable: sandboxes that hand a process only its workspace do
// it, and so do locked-down CI runners. Depending on it directly turns an
// unfriendly environment into a crashing test, which says nothing about the
// code under test.
//
// So the scratch root is the first of these that accepts a write probe:
//
//   1. `SBP_TEST_SCRATCH_DIR`, when the environment names one;
//   2. `temp_directory_path()`;
//   3. the current working directory.
//
// `scratch_dir` returns a directory below that root, created on first use, and
// `scratch_file` a path for a single file the caller creates itself.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

namespace sbp::test {

inline const std::filesystem::path& scratch_base() {
    static const std::filesystem::path base = [] {
        namespace fs = std::filesystem;
        std::vector<fs::path> candidates;
        if (const char* env = std::getenv("SBP_TEST_SCRATCH_DIR")) {
            if (*env != '\0') candidates.emplace_back(env);
        }
        std::error_code ec;
        const fs::path temp = fs::temp_directory_path(ec);
        if (!ec) candidates.push_back(temp);
        const fs::path cwd = fs::current_path(ec);
        if (!ec) candidates.push_back(cwd);

        for (const fs::path& candidate : candidates) {
            std::error_code dir_ec;
            fs::create_directories(candidate, dir_ec);
            if (dir_ec) continue;

            const fs::path probe = candidate / ".sbp-scratch-probe.tmp";
            bool writable = false;
            {
                std::ofstream out(probe, std::ios::binary | std::ios::trunc);
                writable = static_cast<bool>(out);
                out.close();
            }
            if (!writable) continue;

            std::error_code rm_ec;
            fs::remove(probe, rm_ec);
            return candidate;
        }
        return candidates.empty() ? fs::path(".") : candidates.front();
    }();
    return base;
}

// A directory under the scratch root, created if it is not there yet.
inline std::filesystem::path scratch_dir(const char* name) {
    namespace fs = std::filesystem;
    const fs::path dir = scratch_base() / name;
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

// A path under the scratch root for a single file; the caller creates it.
inline std::filesystem::path scratch_file(const char* name) {
    return scratch_base() / name;
}

}  // namespace sbp::test
