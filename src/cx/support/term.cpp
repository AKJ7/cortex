/**
 * @file term.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Cargo-style status output, colors and terminal detection.
 */
#include "cx/support/term.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <ranges>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace cx::term {
namespace {

bool g_quiet = false;
bool g_verbose = false;
ColorMode g_color_mode = ColorMode::Auto;

constexpr std::string_view kReset = "\x1b[0m";

std::string_view escape(Style style) {
    switch (style) {
    case Style::Header: return "\x1b[1;32m";
    case Style::Literal: return "\x1b[1;36m";
    case Style::Placeholder: return "\x1b[36m";
    case Style::Warning: return "\x1b[1;33m";
    case Style::Error: return "\x1b[1;31m";
    case Style::Note: return "\x1b[1;36m";
    case Style::Bold: return "\x1b[1m";
    case Style::Dim: return "\x1b[2m";
    }
    return "";
}

bool env_set(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0';
}

bool env_forces_color(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' && std::string_view{value} != "0";
}

#ifdef _WIN32
constexpr int kStdin = 0;
constexpr int kStdout = 1;
constexpr int kStderr = 2;

/// A console only interprets ANSI escape codes after it is asked to.
bool enable_virtual_terminal(int fd) {
    HANDLE h = ::GetStdHandle(fd == kStdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    DWORD mode = 0;
    if (h == INVALID_HANDLE_VALUE || ::GetConsoleMode(h, &mode) == 0) {
        return false;
    }
    return (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0 ||
           ::SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
}

bool is_terminal(int fd) { return ::_isatty(fd) != 0 && (fd == kStdin || enable_virtual_terminal(fd)); }
#else
constexpr int kStdin = STDIN_FILENO;
constexpr int kStdout = STDOUT_FILENO;
constexpr int kStderr = STDERR_FILENO;

bool is_terminal(int fd) { return ::isatty(fd) == 1; }
#endif

/// Terminal capability of a stream, independent of --color. Computed once per stream.
bool auto_colors(Stream stream) {
    static const auto detect = [](int fd) {
        if (env_set("NO_COLOR")) {
            return false;
        }
        if (env_forces_color("CLICOLOR_FORCE") || env_forces_color("FORCE_COLOR")) {
            return true;
        }
        if (const char* term = std::getenv("TERM"); term != nullptr && std::string_view{term} == "dumb") {
            return false;
        }
        return is_terminal(fd);
    };
    static const bool out = detect(kStdout);
    static const bool err = detect(kStderr);
    return stream == Stream::Out ? out : err;
}

} // namespace

Result<ColorMode> parse_color_mode(std::string_view text) {
    if (text == "auto") {
        return ColorMode::Auto;
    }
    if (text == "always") {
        return ColorMode::Always;
    }
    if (text == "never") {
        return ColorMode::Never;
    }
    return fail("invalid value `{}` for `--color` (expected `auto`, `always` or `never`)", text);
}

void set_color_mode(ColorMode mode) { g_color_mode = mode; }
ColorMode color_mode() { return g_color_mode; }

bool colors_enabled(Stream stream) {
    switch (g_color_mode) {
    case ColorMode::Always: return true;
    case ColorMode::Never: return false;
    case ColorMode::Auto: return auto_colors(stream);
    }
    return false;
}

bool is_interactive(Stream stream) {
    if (const char* term = std::getenv("TERM"); term != nullptr && std::string_view{term} == "dumb") {
        return false;
    }
    static const bool out = is_terminal(kStdout);
    static const bool err = is_terminal(kStderr);
    return stream == Stream::Out ? out : err;
}

std::string paint(std::string_view text, Style style, Stream stream) {
    if (!colors_enabled(stream) || text.empty()) {
        return std::string{text};
    }
    return std::format("{}{}{}", escape(style), text, kReset);
}

std::string paint_padded(std::string_view text, std::size_t width, Style style, Stream stream) {
    std::string out = paint(text, style, stream);
    if (text.size() < width) {
        out.append(width - text.size(), ' ');
    }
    return out;
}

bool stdin_is_terminal() { return is_terminal(kStdin); }

void set_quiet(bool quiet) { g_quiet = quiet; }
bool quiet() { return g_quiet; }
void set_verbose(bool verbose) { g_verbose = verbose; }
bool verbose() { return g_verbose; }

void status(std::string_view verb, std::string_view message) {
    if (g_quiet) {
        return;
    }
    const auto padding = verb.size() < 12 ? std::string(12 - verb.size(), ' ') : std::string{};
    std::println(stderr, "{}{} {}", padding, paint(verb, Style::Header, Stream::Err), message);
}

bool progress(std::string_view verb, std::string_view message) {
    if (g_quiet || !is_interactive(Stream::Err)) {
        return false;
    }
    const auto padding = verb.size() < 12 ? std::string(12 - verb.size(), ' ') : std::string{};
    std::print(stderr, "\r\x1b[2K{}{} {}", padding, paint(verb, Style::Header, Stream::Err), message);
    std::fflush(stderr);
    return true;
}

void clear_screen() {
    if (is_interactive(Stream::Err)) {
        std::fflush(stdout);
        std::print(stderr, "\x1b[2J\x1b[3J\x1b[H");
        std::fflush(stderr);
    }
}

void clear_progress() {
    if (!g_quiet && is_interactive(Stream::Err)) {
        std::print(stderr, "\r\x1b[2K");
        std::fflush(stderr);
    }
}

namespace {
std::atomic<std::size_t> g_warnings{0};
} // namespace

std::size_t warning_count() {
    return g_warnings.load();
}

void warn(std::string_view message) {
    ++g_warnings;
    std::println(stderr, "{}: {}", paint("warning", Style::Warning, Stream::Err), message);
}

void note(std::string_view message) {
    if (!g_quiet) {
        std::println(stderr, "{}: {}", paint("note", Style::Note, Stream::Err), message);
    }
}

void error(std::string_view message) {
    std::string out = paint("error", Style::Error, Stream::Err) + ": ";
    bool first = true;
    for (auto part : message | std::views::split('\n')) {
        std::string_view line{part.begin(), part.end()};
        if (!first) {
            out += '\n';
        }
        first = false;
        // Highlight "note:" labels, keeping any indentation in front of them.
        const auto start = line.find_first_not_of(' ');
        if (start != std::string_view::npos && line.substr(start).starts_with("note:")) {
            out += std::string{line.substr(0, start)} + paint("note", Style::Note, Stream::Err) +
                   std::string{line.substr(start + 4)};
        } else {
            out += line;
        }
    }
    std::println(stderr, "{}", out);
}

} // namespace cx::term
