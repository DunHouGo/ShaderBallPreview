// SPDX-License-Identifier: MIT
#include "sbp/core/paths.hpp"

#include <string>

namespace sbp {

std::string path_utf8(const std::filesystem::path& path) {
#if defined(__cpp_lib_char8_t)
    const std::u8string wide = path.u8string();
    return std::string(wide.begin(), wide.end());
#else
    return path.u8string();
#endif
}

std::string path_native(const std::filesystem::path& path) { return path.string(); }

std::string utf8_to_native(const std::string& utf8) {
#if defined(__cpp_lib_char8_t)
    const std::u8string as_u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
    return std::filesystem::path(as_u8).string();
#else
    return std::filesystem::u8path(utf8).string();
#endif
}

}  // namespace sbp
