// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <utility>
#include <variant>

namespace sbp {

/// Lightweight error type. No exception is thrown across module boundaries;
/// every fallible API returns Result<T> so batch runs never abort on one bad asset.
enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    NotFound,
    IoError,
    ParseError,
    Unsupported,
    RenderFailed,
    OutOfMemory,
    GpuUnavailable,
    Cancelled,
    Internal,
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
    std::string context;  // offending path, regex, tool name, ...

    [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::Ok; }
};

/// Result<T>: either a value or an Error.
template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)) {}                    // NOLINT
    Result(Error error) : value_(std::move(error)) {}                // NOLINT

    [[nodiscard]] bool ok() const noexcept {
        return std::holds_alternative<T>(value_);
    }
    explicit operator bool() const noexcept { return ok(); }

    [[nodiscard]] T& value() { return std::get<T>(value_); }
    [[nodiscard]] const T& value() const { return std::get<T>(value_); }
    [[nodiscard]] Error& error() { return std::get<Error>(value_); }
    [[nodiscard]] const Error& error() const { return std::get<Error>(value_); }

    T value_or(T fallback) { return ok() ? std::get<T>(value_) : std::move(fallback); }

private:
    std::variant<T, Error> value_;
};

inline Error make_error(ErrorCode code, std::string message, std::string context = {}) {
    return Error{code, std::move(message), std::move(context)};
}

}  // namespace sbp
