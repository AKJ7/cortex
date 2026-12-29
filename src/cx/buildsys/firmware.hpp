/**
 * @file firmware.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Bare-metal builds: `[target.<cfg>.build]` (freestanding code, a linker script, raw
 *        images), the dependencies that may be built freestanding, and the size of an ELF image.
 *
 * `freestanding = true` compiles every package with `-ffreestanding` (C++: also without
 * exceptions and RTTI) and links the members' programs without the C runtime's start files, so
 * a board support package's startup code provides the entry point. `linker-script` may name a
 * dependency's file as `{pkg:<name>}/memory.x`. `binary-formats` adds `objcopy` images (`bin`,
 * `hex`) next to the ELF program. Only the root's (workspace root's) sections count.
 */
#pragma once

#include "cx/project/cfg.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::firmware {

/** @brief The firmware settings of a build, merged from the sections that apply to its target. */
struct Settings {
    bool freestanding = false;
    std::optional<std::filesystem::path> linker_script = std::nullopt;
    /** "elf", "bin", "hex", in the order written. */
    std::vector<std::string> binary_formats = {};

    /** Whether any setting is used. */
    [[nodiscard]] bool any() const { return freestanding || linker_script || !binary_formats.empty(); }
};

/**
 * @brief Turns a `linker-script` value into a file.
 *
 * @param text As written: relative to the package root, or `{pkg:<name>}/<path>` in a dependency
 * @param root The root package's directory
 * @param resolution The resolved graph (where dependencies' sources are)
 * @return The absolute path, or an error naming the unknown package or the missing file
 */
Result<std::filesystem::path> resolve_linker_script(std::string_view text, const std::filesystem::path& root,
                                                    const Resolution& resolution);

/**
 * @brief The firmware settings of the root's `[target.<cfg-or-triple>.build]` sections that apply.
 *
 * @param root The root manifest
 * @param platform The platform being built for (`--target`, else the host)
 * @param resolution The resolved graph, for `{pkg:...}` paths
 * @return The settings, or an error when two sections that apply set the same key differently
 */
Result<Settings> settings_for(const Manifest& root, const cfg::Platform& platform, const Resolution& resolution);

/**
 * @brief Whether a runner boots the program on QEMU's emulated board (`qemu-system-<arch> ... -kernel`).
 *
 * Such a program has no arguments of its own: QEMU hands it a command line (`-append`), which it
 * reads through semihosting.
 *
 * @param runner The runner's words
 * @return False for every other runner, QEMU's user mode included
 */
bool boots_kernel(const std::vector<std::string>& runner);

/**
 * @brief The command that runs a built program, through its runner if it has one.
 *
 * @param runner The runner's words (empty: the program runs directly)
 * @param program The program
 * @param args Its arguments; joined into one `-append` when the runner boots a kernel
 * @return The argv
 */
std::vector<std::string> run_command(const std::vector<std::string>& runner, const std::string& program,
                                     const std::vector<std::string>& args);

/**
 * @brief The `-D` arguments that pass the settings to the generated CMake.
 *
 * @param settings The firmware settings
 * @return `CX_FREESTANDING`, `CX_LINKER_SCRIPT` and `CX_BINARY_FORMATS`
 */
std::vector<std::string> cmake_args(const Settings& settings);

/**
 * @brief Whether a build for `platform` is freestanding, before anything is resolved.
 *
 * @param root The root manifest
 * @param platform The platform being built for
 * @return True when a section that applies says `freestanding = true`
 */
bool is_freestanding(const Manifest& root, const cfg::Platform& platform);

/**
 * @brief Checks that every cx dependency may be built freestanding (`package.freestanding = true`).
 *
 * Workspace members don't have to say it: the workspace's own setting is about them.
 *
 * @param resolution The resolved graph
 * @return Nothing, or an error naming the first hosted-only dependency
 */
Result<void> check_freestanding(const Resolution& resolution);

/** @brief Section sizes of a program, as Berkeley `size` counts them. */
struct Size {
    /** Code and read-only data. */
    std::uint64_t text = 0;
    /** Initialized data (in RAM, with a copy in flash). */
    std::uint64_t data = 0;
    /** Zero-initialized data. */
    std::uint64_t bss = 0;
};

/**
 * @brief Reads the sizes of an ELF file's allocated sections.
 *
 * @param bytes The file (32- or 64-bit, either byte order)
 * @return The sizes, or an error if it isn't an ELF file
 */
Result<Size> elf_size(std::string_view bytes);

} // namespace cx::firmware
