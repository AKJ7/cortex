/**
 * @file error.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Error handling for cx: `Error`, `Result<T>`, and the helpers that create and pass errors on.
 *
 * cx throws no exceptions. Fallible functions return `cx::Result<T>` (a std::expected) and errors
 * are propagated Rust-style with the monadic operations: `and_then` (like Rust's `?`/`and_then`),
 * `transform` (`map`) and `transform_error` (`map_err`). Only `cli::main` turns an error into
 * output, and its `ErrorKind` into the exit code.
 */
#pragma once

#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace cx {

/**
 * @brief What went wrong, as far as the exit code is concerned.
 *
 * Each kind has its own documented exit code (exit_code()), so scripts and coding agents can tell
 * a compile error from a resolution failure without reading stderr.
 */
enum class ErrorKind {
    /** Anything else (exit code 1). */
    Other,
    /** A bad flag or argument (2). */
    Usage,
    /** An invalid cx.toml or configuration file (3). */
    Manifest,
    /** The dependencies could not be resolved: the solver's report (4). */
    Resolution,
    /** A network or registry failure, including what `--offline` can't find in the cache (5). */
    Network,
    /** Configuring, compiling or linking failed (6). */
    Build,
    /** Tests failed (7). */
    Test,
    /** `--locked` would change cx.lock (8). */
    Locked,
    /** `cx audit` found advisories or policy violations (9). */
    Audit,
};

/**
 * @brief The process exit code of an error kind.
 *
 * @param kind The kind
 * @return 1 to 9, as listed at ErrorKind
 */
[[nodiscard]] constexpr int exit_code(ErrorKind kind) {
    switch (kind) {
    case ErrorKind::Other: return 1;
    case ErrorKind::Usage: return 2;
    case ErrorKind::Manifest: return 3;
    case ErrorKind::Resolution: return 4;
    case ErrorKind::Network: return 5;
    case ErrorKind::Build: return 6;
    case ErrorKind::Test: return 7;
    case ErrorKind::Locked: return 8;
    case ErrorKind::Audit: return 9;
    }
    return 1;
}

/**
 * @brief The name of an error kind in `--message-format json`'s final `exit` message.
 *
 * @param kind The kind
 * @return Its stable name, e.g. "build-failed"
 */
[[nodiscard]] constexpr std::string_view kind_name(ErrorKind kind) {
    switch (kind) {
    case ErrorKind::Other: return "other";
    case ErrorKind::Usage: return "usage";
    case ErrorKind::Manifest: return "invalid-manifest";
    case ErrorKind::Resolution: return "resolution-failed";
    case ErrorKind::Network: return "network";
    case ErrorKind::Build: return "build-failed";
    case ErrorKind::Test: return "tests-failed";
    case ErrorKind::Locked: return "lockfile-changed";
    case ErrorKind::Audit: return "audit-findings";
    }
    return "other";
}

/** @brief A user-facing error message, and what kind of failure it is. */
class Error {
public:
    explicit Error(std::string message, ErrorKind kind = ErrorKind::Other)
        : message_(std::move(message)), kind_(kind) {}

    [[nodiscard]] const std::string& message() const noexcept { return message_; }
    [[nodiscard]] ErrorKind kind() const noexcept { return kind_; }

    /** @brief Returns the error with `context: ` prepended to its message; the kind stays. */
    [[nodiscard]] Error with_context(std::string_view context) && {
        message_ = std::format("{}: {}", context, message_);
        return std::move(*this);
    }

    /**
     * @brief Returns the error with a kind, unless it already has one.
     *
     * The innermost kind wins: a network failure while building stays a network failure.
     *
     * @param kind The kind for an error that is still `Other`
     * @return The error
     */
    [[nodiscard]] Error with_kind(ErrorKind kind) && {
        if (kind_ == ErrorKind::Other) {
            kind_ = kind;
        }
        return std::move(*this);
    }

private:
    std::string message_;
    ErrorKind kind_ = ErrorKind::Other;
};

template <typename T = void>
using Result = std::expected<T, Error>;

/** @brief Creates an error result: `return fail("could not find `{}`", name);` */
template <typename... Args>
[[nodiscard]] std::unexpected<Error> fail(std::format_string<Args...> fmt, Args&&... args) {
    return std::unexpected(Error{std::format(fmt, std::forward<Args>(args)...)});
}

/** @brief Creates an error result of a kind: `return fail_kind(ErrorKind::Usage, "unknown flag `{}`", flag);` */
template <typename... Args>
[[nodiscard]] std::unexpected<Error> fail_kind(ErrorKind kind, std::format_string<Args...> fmt, Args&&... args) {
    return std::unexpected(Error{std::format(fmt, std::forward<Args>(args)...), kind});
}

/**
 * @brief Re-raises the error of a failed result as another result type.
 *
 * For early returns inside loops where an `and_then` chain does not fit:
 * `if (!r) return forward_error(r);`
 */
template <typename T>
[[nodiscard]] std::unexpected<Error> forward_error(Result<T>& result) {
    return std::unexpected(std::move(result).error());
}

/** @brief For use with `transform_error`: `.transform_error(context("failed to parse `x`"))`. */
[[nodiscard]] inline auto context(std::string text) {
    return [text = std::move(text)](Error error) { return std::move(error).with_context(text); };
}

/** @brief For use with `transform_error`: `.transform_error(with_kind(ErrorKind::Build))` (see Error::with_kind). */
[[nodiscard]] inline auto with_kind(ErrorKind kind) {
    return [kind](Error error) { return std::move(error).with_kind(kind); };
}

} // namespace cx
