/**
 * @file build_script.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Build scripts in C and C++: `build.c`/`build.cpp` compiled for the build machine, run
 *        before the build is generated, and their result file applied to the package.
 *
 * A script runs with a fixed environment (`CX_OUT_DIR`, `CX_PACKAGE_NAME`, the target's `cfg`
 * values, the compilers, the enabled features, `PATH` and the locale; its own empty `HOME` and
 * temporary directory) and reports through the TOML file `CX_RESULT_FILE`. What it reports
 * (sources, include directories, defines, libraries, pkg-config modules) is appended to the
 * package's `[build]` settings, so the CMake and the Ninja backends build it alike. Stamps keep a
 * warm build from compiling or running a script again: it reruns when its sources, the package's
 * cx.toml, its environment, or a `rerun-if-changed` file or `rerun-if-env-changed` variable
 * changes (without `rerun-if-changed`, any file of the package).
 */
#pragma once

#include "cx/buildsys/toolchain.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::build_script {

/** @brief The directory below a build's output directory that holds every package's script. */
inline constexpr std::string_view kDir = "cx-build-scripts";

/**
 * @brief A script's result file, read and checked.
 *
 * Paths are absolute: relative ones in the file are relative to the package root, and every one
 * must lie inside the package or `CX_OUT_DIR`.
 */
struct Output {
    /** C, C++, CUDA or HIP files compiled into the package's library. */
    std::vector<std::filesystem::path> sources = {};
    /** Include directories, passed on to the package's users like `[build] include-dirs`. */
    std::vector<std::filesystem::path> include_dirs = {};
    /** `NAME` or `NAME=VALUE`, for the package's own sources like `[build] defines`. */
    std::vector<std::string> defines = {};
    /** Library names (`z`, `pthread`), linked like `[build] link-libraries`. */
    std::vector<std::string> link_libraries = {};
    /** pkg-config modules cx looks up and applies (`zlib`, `libpng >= 1.6`). */
    std::vector<std::string> pkg_config = {};
    /** Files or directories whose change reruns the script. */
    std::vector<std::filesystem::path> rerun_if_changed = {};
    /** Environment variables whose change reruns the script; cx passes them to it. */
    std::vector<std::string> rerun_if_env_changed = {};
    /** Messages cx prints as warnings when the script has run. */
    std::vector<std::string> warnings = {};
};

/**
 * @brief Reads a script's result file.
 *
 * Unknown keys are warnings. Paths outside the package and `out_dir`, sources that aren't C,
 * C++, CUDA or HIP files, defines that don't start with an identifier and library names with a
 * path in them are errors.
 *
 * @param text The file's contents
 * @param package_root The package's directory
 * @param out_dir The script's `CX_OUT_DIR`
 * @param where The file, for messages
 * @return The result, or an error naming the first wrong entry
 */
Result<Output> parse_output(std::string_view text, const std::filesystem::path& package_root,
                            const std::filesystem::path& out_dir, std::string_view where);

/**
 * @brief The files of a Make-style dependency file (`-MD -MF`), after the first `:`.
 *
 * @param text The dependency file's contents
 * @return The prerequisites, with `\ ` and `$$` unescaped
 */
std::vector<std::filesystem::path> parse_depfile(std::string_view text);

/**
 * @brief The command that compiles a script into a program.
 *
 * @param compiler The host C or C++ compiler
 * @param script The script
 * @param program The program to write
 * @param include_dir The directory with `cx/build.h`
 * @param depfile Where GCC-style compilers write the script's headers (MSVC writes none)
 * @param standard The language standard (`17` for C++17, `11` for C11)
 * @return The argv
 */
std::vector<std::string> compile_command(const std::filesystem::path& compiler, const std::filesystem::path& script,
                                         const std::filesystem::path& program, const std::filesystem::path& include_dir,
                                         const std::filesystem::path& depfile, int standard);

/**
 * @brief Whether a compiler takes MSVC's options (`cl`, `clang-cl`).
 *
 * @param compiler The compiler
 * @return Whether its name is `cl` or `clang-cl`
 */
bool msvc_style(const std::filesystem::path& compiler);

/**
 * @brief The flags pkg-config gave, sorted into what cx's `[build]` settings hold.
 */
struct PkgConfigFlags {
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> link_libraries = {};
    std::vector<std::string> link_flags = {};
};

/**
 * @brief Sorts `pkg-config --cflags` and `--libs` output into include directories, defines,
 *        flags, libraries and link flags.
 *
 * @param cflags The output of `--cflags`
 * @param libs The output of `--libs`
 * @return The sorted flags
 */
PkgConfigFlags split_pkg_config(std::string_view cflags, std::string_view libs);

/**
 * @brief The text of `cx/build.h`, the helpers scripts may include (C and C++, no dependency).
 *
 * @return The header
 */
std::string_view header();

/**
 * @brief The environment variable of a feature: `CX_FEATURE_<NAME>` with `-` and `+` as `_`.
 *
 * @param feature The feature
 * @return The variable's name
 */
std::string feature_variable(std::string_view feature);

/**
 * @brief Appends a script's settings to the package's `[build]` settings and records them in
 *        `Manifest::script`.
 *
 * @param manifest The package
 * @param settings What the script added
 */
void apply(Manifest& manifest, ScriptSettings settings);

/** @brief What run() needs to know about the build. */
struct Options {
    /** The profile's name (`CX_PROFILE`). */
    std::string profile;
    /** The build's output directory; scripts live in its `cx-build-scripts/`. */
    std::filesystem::path output_dir;
    /** The target's toolchain: its triple, and the compilers the scripts are told about. */
    Toolchain toolchain;
};

/**
 * @brief Compiles and runs the build scripts of the resolution's cx packages, when their stamps
 *        say so, and applies every script's result to its package.
 *
 * Dependencies run before what depends on them, the root package (or the members) last.
 *
 * @param resolution The resolution, whose manifests get the results
 * @param options The build
 * @return How many packages have a script, or an error when one doesn't compile, fails, or writes a
 *         wrong result
 */
Result<std::size_t> run(Resolution& resolution, const Options& options);

/**
 * @brief Applies the results the scripts wrote when they last ran, without running anything
 *        (`cx why`).
 *
 * @param resolution The resolution, whose manifests get the results
 * @param output_dir The build's output directory
 */
void apply_stored(Resolution& resolution, const std::filesystem::path& output_dir);

} // namespace cx::build_script
