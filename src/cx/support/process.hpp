/**
 * @file process.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Running programs with an argv vector, never through a shell.
 */
#pragma once

#include "cx/support/error.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
    /** Variables set in the child's environment (replacing cx's values), as (name, value) pairs. */
    std::vector<std::pair<std::string, std::string>> env = {};
    /** Start the child with only `env`, none of cx's own variables (build scripts). */
    bool clear_env = false;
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

/**
 * @brief A program running in the background with everything it starts (`cx watch`).
 *
 * On POSIX systems it runs in a process group of its own, on Windows in a job object, so
 * that stopping it also stops the programs it started (a `cx run`'s program). Its
 * standard streams are cx's. Destroying a running child stops it.
 */
class Child {
public:
    /**
     * @brief Starts a program.
     *
     * @param argv The program (looked up in PATH) and its arguments
     * @return The running child, or an error if it could not be started
     */
    static Result<Child> spawn(const std::vector<std::string>& argv);

    Child(Child&& other) noexcept;
    Child& operator=(Child&& other) noexcept;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    ~Child();

    /**
     * @brief Checks, without waiting, whether the child has finished.
     *
     * @return Its exit code once it has finished, else nullopt
     */
    std::optional<int> poll();

    /**
     * @brief Stops the child and what it started, and waits for it.
     *
     * POSIX: SIGTERM to the process group, then SIGKILL after `grace`. Windows: the job
     * is terminated.
     *
     * @param grace How long to wait for a clean exit before forcing one
     * @return The exit code (128 + the signal for a signaled POSIX process)
     */
    int terminate(std::chrono::milliseconds grace = std::chrono::milliseconds{2000});

private:
    struct State;
    explicit Child(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

/**
 * @brief From now on, Ctrl-C (and SIGTERM) set a flag instead of ending cx.
 *
 * For commands that must stop their children first (`cx watch`).
 */
void catch_interrupts();

/**
 * @brief Whether Ctrl-C (or SIGTERM) arrived since catch_interrupts().
 *
 * @return True once interrupted
 */
bool interrupted();

/**
 * @brief Sets a variable in cx's own environment, which every program cx starts inherits.
 *
 * @param name The variable's name
 * @param value Its value; an empty one removes the variable on Windows
 * @return Nothing, or an error if the system refuses it
 */
Result<void> set_environment(const std::string& name, const std::string& value);

/// Looks up an executable in PATH.
std::optional<std::filesystem::path> find_program(const std::string& name);

/**
 * @brief Looks up an executable in the given directories only.
 *
 * Unlike find_program(), it never looks in the current directory, so a file there can't
 * pose as a cx subcommand. On Windows, the extensions of `PATHEXT` are tried.
 *
 * @param name The program's file name, without a directory
 * @param dirs The directories to search, in order
 * @return The first executable found, or nullopt
 */
std::optional<std::filesystem::path> find_program_in(const std::string& name,
                                                     const std::vector<std::filesystem::path>& dirs);

/**
 * @brief The absolute directories of `PATH`, in order.
 *
 * Empty and relative entries are left out: they would mean the current directory.
 *
 * @return The directories
 */
std::vector<std::filesystem::path> path_directories();

/**
 * @brief The version of the GNU C library cx runs with, on Linux.
 *
 * A static (musl) cx asks `getconf GNU_LIBC_VERSION` instead of the library itself.
 *
 * @return "2.39", or nullopt where there is no glibc or it can't be told
 */
std::optional<std::string> glibc_version();

/**
 * @brief The user and group cx runs as, for containers that should write files as them.
 *
 * @return Their numbers, or nullopt on Windows
 */
std::optional<std::pair<unsigned, unsigned>> user_and_group();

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
