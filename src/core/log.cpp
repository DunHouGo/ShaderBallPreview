// SPDX-License-Identifier: MIT
#include "sbp/core/log.hpp"

#include <cstdio>
#include <mutex>

namespace sbp {

namespace {
LogLevel g_level = LogLevel::Warn;
std::mutex g_mutex;

const char* level_tag(LogLevel level) {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO ";
        case LogLevel::Warn: return "WARN ";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Off: return "OFF  ";
    }
    return "?????";
}
}  // namespace

void Logger::set_level(LogLevel level) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_level = level;
}

LogLevel Logger::level() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_level;
}

void Logger::log(LogLevel level, const std::string& message) {
    detail::log_impl(level, nullptr, 0, message);
}

namespace detail {

void log_impl(LogLevel level, const char* file, int line, const std::string& message) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (level < g_level || g_level == LogLevel::Off) return;
    if (file != nullptr) {
        std::fprintf(stderr, "[%s] %s (%s:%d)\n", level_tag(level), message.c_str(), file, line);
    } else {
        std::fprintf(stderr, "[%s] %s\n", level_tag(level), message.c_str());
    }
}

}  // namespace detail
}  // namespace sbp
