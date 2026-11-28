#pragma once

// Error handling for cx: no exceptions. Fallible functions return `cx::Result<T>`
// (a std::expected) and errors are propagated Rust-style with the monadic
// operations: `and_then` (like Rust's `?`/`and_then`), `transform` (`map`) and
// `transform_error` (`map_err`). Only `cli::main` turns an error into output.

#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace cx {

/// A user-facing error message.
class Error {
public:
    explicit Error(std::string message) : message_(std::move(message)) {}

    [[nodiscard]] const std::string& message() const noexcept { return message_; }

    /// Returns the error with `context: ` prepended to its message.
    [[nodiscard]] Error with_context(std::string_view context) && {
        message_ = std::format("{}: {}", context, message_);
        return std::move(*this);
    }

private:
    std::string message_;
};

template <typename T = void>
using Result = std::expected<T, Error>;

/// Creates an error result: `return fail("could not find `{}`", name);`
template <typename... Args>
[[nodiscard]] std::unexpected<Error> fail(std::format_string<Args...> fmt, Args&&... args) {
    return std::unexpected(Error{std::format(fmt, std::forward<Args>(args)...)});
}

/// Re-raises the error of a failed result as another result type, for early returns
/// inside loops where an `and_then` chain does not fit:
///   if (!r) return forward_error(r);
template <typename T>
[[nodiscard]] std::unexpected<Error> forward_error(Result<T>& result) {
    return std::unexpected(std::move(result).error());
}

/// For use with `transform_error`: `.transform_error(context("failed to parse `x`"))`.
[[nodiscard]] inline auto context(std::string text) {
    return [text = std::move(text)](Error error) { return std::move(error).with_context(text); };
}

} // namespace cx
