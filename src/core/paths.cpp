// SPDX-License-Identifier: MIT
#include "sbp/core/paths.hpp"

#include <string>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <cstdint>
#include <mach-o/dyld.h>
#endif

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

std::filesystem::path path_from_utf8(const std::string& utf8) {
#if defined(__cpp_lib_char8_t)
    const std::u8string as_u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
    return std::filesystem::path(as_u8);
#else
    return std::filesystem::u8path(utf8);
#endif
}

std::string utf8_to_native(const std::string& utf8) { return path_from_utf8(utf8).string(); }

std::string executable_directory() {
    namespace fs = std::filesystem;
    std::error_code ec;
#if defined(_WIN32)
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length > 0 && length < path.size()) {
        path.resize(length);
        return path_utf8(fs::path(path).parent_path());
    }
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> raw(size);
    if (_NSGetExecutablePath(raw.data(), &size) == 0) {
        const fs::path path(raw.data());
        const auto resolved = fs::weakly_canonical(path, ec);
        return path_utf8((ec ? path : resolved).parent_path());
    }
#elif defined(__linux__)
    const auto path = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) return path_utf8(path.parent_path());
#endif
    return path_utf8(fs::current_path(ec));
}

#if defined(_WIN32)
namespace {

std::string wide_to_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                             static_cast<int>(text.size()), nullptr, 0, nullptr,
                                             nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(),
                          needed, nullptr, nullptr);
    return out;
}

}  // namespace
#endif

std::vector<std::string> command_line_utf8() {
#if defined(_WIN32)
    // Splitting follows the documented MSVC rules: arguments are separated by
    // blanks, a pair of quotes toggles quoting, and a run of backslashes only
    // escapes the quote that follows it.
    const wchar_t* cursor = ::GetCommandLineW();
    if (cursor == nullptr) return {};

    std::vector<std::string> args;
    for (;;) {
        while (*cursor == L' ' || *cursor == L'\t') ++cursor;
        if (*cursor == L'\0') break;

        std::wstring arg;
        bool quoted = false;
        while (*cursor != L'\0') {
            if (!quoted && (*cursor == L' ' || *cursor == L'\t')) break;
            std::size_t backslashes = 0;
            while (*cursor == L'\\') {
                ++backslashes;
                ++cursor;
            }
            if (*cursor == L'"') {
                arg.append(backslashes / 2, L'\\');
                if (backslashes % 2 == 0) {
                    quoted = !quoted;
                } else {
                    arg.push_back(L'"');
                }
                ++cursor;
                continue;
            }
            arg.append(backslashes, L'\\');
            if (*cursor == L'\0') break;
            arg.push_back(*cursor);
            ++cursor;
        }
        args.push_back(wide_to_utf8(arg));
    }
    return args;
#else
    return {};
#endif
}

}  // namespace sbp
