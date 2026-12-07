// SPDX-License-Identifier: MIT
#pragma once

#include <chrono>
#include <cstdio>
#include <string>

namespace sbp {

enum class LogLevel { Trace = 0, Debug, Info, Warn, Error, Off };

/// Minimal logging facade. Intentionally dependency-free so the detector and
/// serializer can be embedded in the Python wheel and MCP server without a
/// logging framework.
class Logger {
public:
    static void set_level(LogLevel level);
    static LogLevel level();
    static void log(LogLevel level, const std::string& message);
};

namespace detail {
void log_impl(LogLevel level, const char* file, int line, const std::string& message);
}

#define SBP_LOG(level, msg) \
    ::sbp::detail::log_impl(level, __FILE__, __LINE__, (msg))

#define SBP_TRACE(msg) SBP_LOG(::sbp::LogLevel::Trace, msg)
#define SBP_DEBUG(msg) SBP_LOG(::sbp::LogLevel::Debug, msg)
#define SBP_INFO(msg)  SBP_LOG(::sbp::LogLevel::Info, msg)
#define SBP_WARN(msg)  SBP_LOG(::sbp::LogLevel::Warn, msg)
#define SBP_ERROR(msg) SBP_LOG(::sbp::LogLevel::Error, msg)

/// Monotonic wall-clock timer used by the batch engine and the benchmark harness.
class ScopedTimer {
public:
    ScopedTimer() : start_(std::chrono::steady_clock::now()) {}
    [[nodiscard]] double elapsed_ms() const {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - start_)
            .count();
    }
    void reset() { start_ = std::chrono::steady_clock::now(); }

private:
    std::chrono::steady_clock::time_point start_;
};

}  // namespace sbp
