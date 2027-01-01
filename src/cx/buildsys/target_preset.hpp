/**
 * @file target_preset.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Target presets: WebAssembly, Android, iOS and bare-metal settings for
 *        `[target.<triple>]`, from the SDKs found on this machine, and the Android runner.
 *
 * A preset is a starting point: `cx target add` writes the same keys a user would write by
 * hand (`cmake-toolchain-file`, `cc`, `cxx`, `runner`, `cmake-defines`) into `.cx/config.toml`,
 * where they can be edited. SDKs, compilers and runners are only found, never downloaded.
 * Bare-metal presets (Cortex-M, RISC-V, ESP32) use the GNU cross compilers in PATH, CMake's
 * `Generic` system with static-library compiler checks, the CPU's flags, and QEMU with
 * semihosting as the runner where QEMU has a matching machine.
 */
#pragma once

#include "cx/buildsys/compilers.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::presets {

/** @brief One preset: the triple, and where its SDK and runner come from. */
struct Preset {
    std::string triple;
    std::string summary;
    /** How the SDK is found, for `cx target list`, e.g. "`EMSDK` or `em-config`". */
    std::string sdk_hint;
    /** The program that runs its executables, e.g. "node". */
    std::string runner;
};

/**
 * @brief Every preset, in display order.
 *
 * @return The presets
 */
const std::vector<Preset>& all();

/**
 * @brief The preset of a triple.
 *
 * @param triple A target triple
 * @return The preset, or nullopt if cx has none for it
 */
std::optional<Preset> find(std::string_view triple);

/** @brief What a preset can see of the machine; tests give it a fake one. */
struct Environment {
    /** An environment variable, if it's set and not empty. */
    std::function<std::optional<std::string>(std::string_view)> variable;
    /** A program in PATH. */
    std::function<std::optional<std::filesystem::path>(std::string_view)> program;
    /** A command's trimmed standard output, if it ran and succeeded (`xcrun`, `em-config`). */
    std::function<std::optional<std::string>(const std::vector<std::string>&)> output;
    /**
     * cx's managed cross GCC for a triple such as `arm-none-eabi`: nullopt when cx has none. Only asked
     * for when PATH has no such compiler.
     */
    std::function<Result<std::optional<compilers::Installed>>(std::string_view)> managed;
    /** The running cx, for the Android runner. */
    std::filesystem::path cx;

    /**
     * @brief The real environment.
     *
     * @param fetch Whether a missing managed cross compiler may be downloaded
     * @return An environment that reads the process's variables and PATH
     */
    static Environment system(compilers::Fetch fetch);
};

/** @brief Choices for `cx target add`. */
struct Options {
    /** Android: the API level (default 24); iOS: the deployment target (default "15.0"). */
    std::optional<std::string> api = std::nullopt;
};

/** @brief The settings a preset writes for a target. */
struct Settings {
    std::optional<std::filesystem::path> toolchain_file;
    /** The compilers (bare-metal presets). */
    std::optional<std::filesystem::path> cc = std::nullopt;
    std::optional<std::filesystem::path> cxx = std::nullopt;
    std::vector<std::string> runner;
    std::map<std::string, std::string> cmake_defines;
    /** Where the SDK is, for messages. */
    std::string sdk;
    /** Things the user should know, e.g. that the runner isn't installed. */
    std::vector<std::string> notes;
};

/**
 * @brief Computes a preset's settings from the SDK this machine has.
 *
 * @param triple The preset's triple
 * @param options `--api`
 * @param env The machine
 * @return The settings, or an error naming the environment variable to set when the SDK
 *         isn't found, or the presets that exist when there's none for `triple`
 */
Result<Settings> settings(std::string_view triple, const Options& options, const Environment& env);

/**
 * @brief The `[target.<triple>]` section for `.cx/config.toml`.
 *
 * @param triple The target triple
 * @param settings The preset's settings
 * @return TOML text, starting with a comment that says it came from a preset
 */
std::string config_section(std::string_view triple, const Settings& settings);

/**
 * @brief Quotes a word for the POSIX shell `adb shell` runs on the device.
 *
 * @param word An argument
 * @return The word in single quotes (`'` written as `'\''`), unless it's plainly safe
 */
std::string shell_quote(std::string_view word);

/**
 * @brief `cx __run-android <exe> [args...]`: runs a program on a device or emulator with adb.
 *
 * Pushes it to `/data/local/tmp/cx/`, runs it there with the arguments, removes it, and
 * returns its exit code.
 *
 * @param adb The adb program
 * @param program The executable to run
 * @param args Its arguments
 * @return The program's exit code, or an error if adb fails before it runs
 */
Result<int> run_android(const std::filesystem::path& adb, const std::filesystem::path& program,
                        const std::vector<std::string>& args);

} // namespace cx::presets
