// SPDX-License-Identifier: MIT
#include "sbp/api.hpp"

namespace sbp {

VersionInfo version_info() {
#ifdef SBP_GIT_SHA
    constexpr const char* sha = SBP_GIT_SHA;
#else
    constexpr const char* sha = "unknown";
#endif
#ifdef NDEBUG
    constexpr const char* build = "Release";
#else
    constexpr const char* build = "Debug";
#endif
    return VersionInfo{kVersion, sha, build};
}

}  // namespace sbp
