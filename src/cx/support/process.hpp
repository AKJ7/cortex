/**
 * @file process.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Running programs with an argv vector, never through a shell.
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::process {

struct Options {
    std::optional<std::filesystem::path> cwd = std::nullopt;
    /// Capture stdout into Output::stdout_text instead of inheriting it.
    bool capture_stdout = false;
    /// Discard stderr (only meaningful for probing commands).
    bool silence_stderr = false;
    /// Send the child's stdout to our stderr (keeps build chatter out of program output).
    bool stdout_to_stderr = false;
    /// Receive the child's stdout (and stderr, merged into it) as it arrives instead of
    /// letting it through, e.g. to draw a progress bar. Output::stdout_text stays empty.
    std::function<void(std::string_view)> on_output = nullptr;
    /// Written to the child's standard input (then closed) instead of inheriting cx's.
    /// Meant for small inputs, such as a credential provider's request.
    std::optional<std::string> input = std::nullopt;
    /** The child handles Ctrl-C itself (libFuzzer): cx ignores it meanwhile and returns the child's exit code. */
    bool forward_interrupt = false;
};

struct Output {
    int exit_code = 0;
    std::string stdout_text;

    [[nodiscard]] bool ok() const { return exit_code == 0; }
};

/// Runs a program (looked up in PATH) and waits for it. Fails only if it could not be
/// started; a non-zero exit code is reported in Output::exit_code.
Result<Output> run(const std::vector<std::string>& argv, const Options& options = {});

/// Like run(), but a non-zero exit code is an error.
Result<Output> run_checked(const std::vector<std::string>& argv, const Options& options = {});

/// Looks up an executable in PATH.
std::optional<std::filesystem::path> find_program(const std::string& name);

/**
 * @brief The version of the GNU C library cx runs with, on Linux.
 *
 * A static (musl) cx asks `getconf GNU_LIBC_VERSION` instead of the library itself.
 *
 * @return "2.39", or nullopt where there is no glibc or it can't be told
 */
std::optional<std::string> glibc_version();

/// The absolute path of the running program, with symbolic links resolved (for
/// `cx self update`, which replaces it).
Result<std::filesystem::path> current_executable();

/// Renders argv as a shell-like string for display.
std::string to_display(const std::vector<std::string>& argv);

/// Quotes one argument so that CommandLineToArgvW (and the MSVC runtime) reads it
/// back unchanged. Used to build Windows command lines; portable so it can be tested.
std::string windows_quote(std::string_view arg);

/// The command line CreateProcessW gets for `argv`.
std::string windows_command_line(const std::vector<std::string>& argv);

} // namespace cx::process
