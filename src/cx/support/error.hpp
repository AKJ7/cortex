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

#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

/** @brief A range of bytes in a text. */
struct SourceSpan {
    std::size_t offset = 0;
    std::size_t length = 0;
};

/**
 * @brief A change to the file that solves an error, shown as a difference. cx never makes it by itself.
 */
struct ErrorFix {
    /** What it does, such as "put it in quotes". */
    std::string message;
    /** The bytes to replace, and what with; an empty span inserts. */
    std::vector<std::pair<SourceSpan, std::string>> edits;
    /** Whether it is surely what the user meant; otherwise it is shown as a possible fix. */
    bool certain = true;
};

/**
 * @brief The place in a file an error is about.
 *
 * Parsers know only the span. Whoever read the file adds its name and text (Error::in_source), and
 * only then is the source shown: files with secrets, such as credentials.toml, must never get them.
 */
struct ErrorLocation {
    SourceSpan span;
    /** What to write under the span: a few words on what is wrong there. */
    std::string label;
    /** Other places in the same file that belong to the error, such as the first of two definitions. */
    std::vector<std::pair<SourceSpan, std::string>> related;
    /** What would solve it, if that is clear. */
    std::optional<ErrorFix> fix;
    /** The file's name, as shown to the user. */
    std::string source_name;
    /** The whole file; null until Error::in_source. */
    std::shared_ptr<const std::string> text;
};

/**
 * @brief A user-facing error message, what kind of failure it is, and optionally where in a file it is.
 *
 * A message says what is wrong and then, after a semicolon, how to solve it: "`x` is not a version; write
 * three numbers". The two parts are headline() and help(), which errors with a place show separately.
 */
class Error {
public:
    explicit Error(std::string message, ErrorKind kind = ErrorKind::Other)
        : message_(std::move(message)), kind_(kind) {}

    [[nodiscard]] const std::string& message() const noexcept { return message_; }
    [[nodiscard]] ErrorKind kind() const noexcept { return kind_; }

    /** @brief The message up to its advice: what is wrong. Only errors with a place are split. */
    [[nodiscard]] std::string_view headline() const noexcept {
        const std::string_view message = message_;
        return help_length_ == 0 ? message : message.substr(0, message.size() - help_length_ - kSeparator.size());
    }
    /** @brief The advice at the end of the message: how to solve it. Empty without one, or without a place. */
    [[nodiscard]] std::string_view help() const noexcept {
        return std::string_view{message_}.substr(message_.size() - help_length_);
    }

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

    /**
     * @brief Returns the error with the place it is about, unless it already has one.
     *
     * The innermost place wins, as it is the most precise.
     *
     * @param span The bytes in the file being parsed
     * @param label What to write under them: a few words, as the message is right above
     * @return The error
     */
    [[nodiscard]] Error at(SourceSpan span, std::string label) && {
        if (!location_) {
            location_ = std::make_shared<const ErrorLocation>(ErrorLocation{
                .span = span, .label = std::move(label), .related = {}, .fix = {}, .source_name = {}, .text = nullptr});
            help_length_ = advice_length(message_);
        }
        return std::move(*this);
    }

    /**
     * @brief Returns the error with another place in the same file that belongs to it.
     *
     * Does nothing for an error without a place of its own.
     *
     * @param span The other bytes
     * @param label What to write under them
     * @return The error
     */
    [[nodiscard]] Error also_at(SourceSpan span, std::string label) && {
        if (location_) {
            auto located = *location_;
            located.related.emplace_back(span, std::move(label));
            location_ = std::make_shared<const ErrorLocation>(std::move(located));
        }
        return std::move(*this);
    }

    /**
     * @brief Returns the error with a change to the file that solves it, unless it already has one.
     *
     * Does nothing for an error without a place.
     *
     * @param fix The change
     * @return The error
     */
    [[nodiscard]] Error with_fix(ErrorFix fix) && {
        if (location_ && !location_->fix) {
            auto located = *location_;
            located.fix = std::move(fix);
            location_ = std::make_shared<const ErrorLocation>(std::move(located));
        }
        return std::move(*this);
    }

    /**
     * @brief Returns the error with the file its place is in, so that the source can be shown.
     *
     * Does nothing for an error without a place, or one whose file is already known. Never use it for
     * a file that may contain secrets.
     *
     * @param name The file's name, as shown to the user
     * @param text The file's whole text, which the spans refer to
     * @return The error
     */
    [[nodiscard]] Error in_source(std::string_view name, std::string_view text) && {
        if (location_ && !location_->text) {
            auto located = *location_;
            located.source_name = name;
            located.text = std::make_shared<const std::string>(text);
            location_ = std::make_shared<const ErrorLocation>(std::move(located));
        }
        return std::move(*this);
    }

    /** @brief The place the error is about, or null. Copies of an error share it. */
    [[nodiscard]] const std::shared_ptr<const ErrorLocation>& location() const noexcept { return location_; }

private:
    static constexpr std::string_view kSeparator = "; ";

    /// The length of what follows the first semicolon that isn't inside quoted code.
    static std::size_t advice_length(std::string_view message) {
        bool quoted = false;
        for (std::size_t i = 0; i < message.size(); ++i) {
            quoted = message[i] == '`' ? !quoted : quoted;
            if (!quoted && message.substr(i).starts_with(kSeparator)) {
                return message.size() - i - kSeparator.size();
            }
        }
        return 0;
    }

    std::string message_;
    std::size_t help_length_ = 0; // counted from the end, as contexts are put in front
    ErrorKind kind_ = ErrorKind::Other;
    std::shared_ptr<const ErrorLocation> location_;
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

/** @brief For use with `transform_error`: adds a fix, if there is one (see Error::with_fix). */
[[nodiscard]] inline auto with_fix(std::optional<ErrorFix> fix) {
    return [fix = std::move(fix)](Error error) { return fix ? std::move(error).with_fix(*fix) : std::move(error); };
}

/**
 * @brief For use with `transform_error`: `.transform_error(in_source(path.string(), text))` (see Error::in_source).
 *
 * @param name The file's name; must outlive the returned function
 * @param text The file's text; must outlive the returned function
 * @return The function
 */
[[nodiscard]] inline auto in_source(std::string_view name, std::string_view text) {
    return [name, text](Error error) { return std::move(error).in_source(name, text); };
}

} // namespace cx
