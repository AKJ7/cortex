/**
 * @file process.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The platform-independent parts of process.hpp.
 *
 * Starting processes is in process_posix.cpp and process_win.cpp.
 */
#include "cx/support/process.hpp"

#include <cstddef>
#include <cstdlib>
#include <ranges>
#include <string_view>

#if defined(__GLIBC__)
#include <gnu/libc-version.h>
#endif

namespace cx::process {

std::vector<std::filesystem::path> path_directories() {
#ifdef _WIN32
    constexpr char kSeparator = ';';
#else
    constexpr char kSeparator = ':';
#endif
    std::vector<std::filesystem::path> out;
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr) {
        return out;
    }
    for (auto part : std::string_view{path_env} | std::views::split(kSeparator)) {
        std::filesystem::path dir{std::string{part.begin(), part.end()}};
        if (!dir.empty() && dir.is_absolute()) {
            out.push_back(std::move(dir));
        }
    }
    return out;
}

std::optional<std::string> glibc_version() {
#if defined(__GLIBC__)
    return std::string{gnu_get_libc_version()};
#elif defined(__linux__)
    // Prints "glibc 2.39"; fails where the C library isn't glibc.
    auto out = run({"getconf", "GNU_LIBC_VERSION"}, {.capture_stdout = true, .silence_stderr = true});
    if (!out || !out->ok() || !out->stdout_text.starts_with("glibc ")) {
        return std::nullopt;
    }
    auto version = out->stdout_text.substr(6);
    while (!version.empty() && (version.back() == '\n' || version.back() == '\r' || version.back() == ' ')) {
        version.pop_back();
    }
    return version.empty() ? std::nullopt : std::optional{version};
#else
    return std::nullopt;
#endif
}

std::string to_display(const std::vector<std::string>& argv) {
    std::string out;
    for (const auto& arg : argv) {
        if (!out.empty()) {
            out += ' ';
        }
        if (arg.empty() || arg.find_first_of(" \t\"'$\\") != std::string::npos) {
            out += '\'';
            for (char c : arg) {
                if (c == '\'') {
                    out += "'\\''";
                } else {
                    out += c;
                }
            }
            out += '\'';
        } else {
            out += arg;
        }
    }
    return out;
}

std::string windows_quote(std::string_view arg) {
    // An argument without blanks or quotes needs no quoting (but an empty one does).
    if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string_view::npos) {
        return std::string{arg};
    }
    // The rules of CommandLineToArgvW: backslashes are literal unless they precede a
    // quote, where 2n backslashes give n, and 2n+1 give n plus a literal quote.
    std::string out = "\"";
    std::size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            out.append(2 * backslashes + 1, '\\');
        } else {
            out.append(backslashes, '\\');
        }
        backslashes = 0;
        out += c;
    }
    // Before the closing quote, every backslash must be doubled.
    out.append(2 * backslashes, '\\');
    out += '"';
    return out;
}

std::string windows_command_line(const std::vector<std::string>& argv) {
    std::string out;
    for (const auto& arg : argv) {
        if (!out.empty()) {
            out += ' ';
        }
        out += windows_quote(arg);
    }
    return out;
}

Result<Output> run_checked(const std::vector<std::string>& argv, const Options& options) {
    return run(argv, options).and_then([&](Output output) -> Result<Output> {
        if (!output.ok()) {
            return fail("command `{}` failed with exit code {}", to_display(argv), output.exit_code);
        }
        return output;
    });
}

} // namespace cx::process
