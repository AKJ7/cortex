/**
 * @file cmake_external.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Plain CMake dependencies under the Ninja backend: what their users get, read from CMake's
 *        file API.
 *
 * The Ninja backend builds cx packages itself, but a plain CMake project's targets only exist in
 * CMake. cx writes a small project (`cmake_gen`'s generate_external_cmake()) with the same
 * preamble and `add_subdirectory()` as the CMake backend and one probe executable per dependency
 * that links it, configures it with a codemodel query, and reads what each probe gets compared to
 * a probe that links nothing: include directories, defines, options and the link line. Ninja then
 * builds the probes that depend on something CMake builds (the build tree's own Ninja, or
 * `cmake --build`), which builds the dependencies' libraries; the others need no build step.
 */
#pragma once

#include "cx/buildsys/build_model.hpp"
#include "cx/formats/json.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cx::cmake_external {

/** @brief The probe that links nothing, which every other probe is compared to. */
inline constexpr std::string_view kBaseProbe = "cx_probe";
/** @brief The base probe's C twin, when the build has C and C++ (its flags are C's). */
inline constexpr std::string_view kCProbe = "cx_probe__c";
/** @brief A shared library linking nothing, for the toolchain's shared-library link flags. */
inline constexpr std::string_view kSharedProbe = "cx_probe__shared";

/**
 * @brief The command-line rules a fragment is written for.
 *
 * CMake quotes the file API's command fragments for the shell of the platform it runs on.
 */
enum class Shell {
    /** Quotes and backslash escapes, as a POSIX shell reads them. */
    Posix,
    /** Windows' command-line rules: backslashes are literal except before a double quote. */
    Windows,
};

/** @brief The shell of the platform cx runs on, which is CMake's too. */
#ifdef _WIN32
inline constexpr Shell kHostShell = Shell::Windows;
#else
inline constexpr Shell kHostShell = Shell::Posix;
#endif

/**
 * @brief The probe executable of a plain CMake dependency.
 *
 * @param package The dependency's name
 * @return `cx_probe_<id>`
 */
std::string probe_target(std::string_view package);

/** @brief What users of a plain CMake dependency get. */
struct Usage {
    /** Include directories (`SYSTEM`, as `add_subdirectory(... SYSTEM)` makes them). */
    std::vector<build_model::Include> includes;
    std::vector<std::string> defines;
    /** Compile options beyond the base probe's (`-std=` aside: the users' standard wins). */
    std::vector<std::string> flags;
    /** Library files on the link line, absolute. */
    std::vector<std::filesystem::path> libraries;
    /** Other words of the link line: `-lm`, `-pthread`, link options, Windows' `bcrypt.lib`. */
    std::vector<std::string> link_items;
};

/**
 * @brief What CMake made of a toolchain (a toolchain file, `cmake-defines`): its compilers and flags.
 *
 * The flags are the base probe's: CMAKE_<LANG>_FLAGS and the build type's, the sysroot and
 * target, and the generated project's global settings (sanitizers, LTO, coverage, freestanding
 * code, static programs), which the Ninja backend uses instead of its own.
 */
struct Toolchain {
    std::map<Language, std::filesystem::path> compilers;
    /** Every compile's flags, per language. */
    std::map<Language, std::vector<std::string>> compile_flags;
    /** Directory-wide defines and include directories the toolchain adds. */
    std::vector<std::string> defines;
    std::vector<build_model::Include> includes;
    /** The flags on an executable's link line, and on a shared library's (empty: none possible). */
    std::vector<std::string> executable_link_flags;
    std::vector<std::string> shared_link_flags;
    bool shared_libraries = true;
    /** What CMake appends to a program's name (`.js` with Emscripten). */
    std::string executable_suffix;
    /** A GPU language's compiler (nvcc, or Clang) and its flags (architectures, build type, global settings). */
    struct Gpu {
        std::filesystem::path compiler;
        /** CMake's compiler id: "NVIDIA" or "Clang". */
        std::string id;
        std::vector<std::string> flags;
    };
    /** "CUDA" and "HIP", when the build has such sources. */
    std::map<std::string, Gpu> gpu = {};
};

/**
 * @brief Reads what CMake made of the toolchain, from the base probes and the toolchains object.
 *
 * @param build_dir The configured build directory
 * @return The toolchain, or an error when the reply is missing or lacks the base probe
 */
Result<Toolchain> read_toolchain(const std::filesystem::path& build_dir);

/**
 * @brief Asks CMake for the codemodel and toolchains of a build tree, before configuring it.
 *
 * @param build_dir The build directory
 * @return Nothing, or an error from writing the query
 */
Result<void> request(const std::filesystem::path& build_dir);

/**
 * @brief Reads what each dependency's probe gets from the build tree's file-API reply.
 *
 * @param build_dir The configured build directory
 * @param packages The plain CMake dependencies
 * @return The usage of each, or an error when the reply is missing or lacks a probe
 */
Result<std::map<std::string, Usage>> read(const std::filesystem::path& build_dir,
                                          const std::vector<std::string>& packages);

/** @brief The libraries of one project in a build tree. */
struct BuiltLibraries {
    /** Static libraries that were built, absolute. */
    std::vector<std::filesystem::path> archives;
    /** The names of targets that were built as shared libraries. */
    std::vector<std::string> shared;
};

/**
 * @brief Finds the libraries that a project's own CMake files declare and that are built.
 *
 * @param build_dir The configured build directory, for which request() was called before
 * @param sources The project's directory
 * @return The libraries, or an error when the reply is missing
 */
Result<BuiltLibraries> libraries_of(const std::filesystem::path& build_dir, const std::filesystem::path& sources);

/** @brief What Ninja runs to build what CMake builds for the dependencies. */
struct BuildStep {
    /** The probes CMake has something to build for (a library of the dependency, an external project). */
    std::vector<std::string> targets;
    /** The build tree's Ninja, when CMake wrote Ninja files: run directly, without `cmake --build`. */
    std::optional<std::filesystem::path> ninja;
};

/**
 * @brief Reads what CMake must build for the dependencies' probes, from the codemodel and the cache.
 *
 * A probe whose target depends on nothing CMake builds (a system, vcpkg, pkg-config, Conan or
 * xmake package: imported targets only) needs no build step, so a warm build doesn't run CMake
 * for it: its own executable is never used.
 *
 * @param build_dir The configured build directory
 * @param usages What each dependency's probe gets (read()): a library below `build_dir` is built there
 * @return The step (no targets: nothing to build), or an error when the reply is missing or lacks a probe
 */
Result<BuildStep> build_step(const std::filesystem::path& build_dir, const std::map<std::string, Usage>& usages);

/**
 * @brief What a probe gets beyond the base probe, from two file-API target objects.
 *
 * A link-line word is a library file below `build_dir`, except on Windows, where CMake names the
 * libraries the linker searches for (`bcrypt.lib`) without a directory: such a word is a file only
 * when it's in `built`.
 *
 * @param probe The dependency's probe (`target-*.json`)
 * @param base The base probe
 * @param build_dir Where relative link-line paths start
 * @param shell The rules CMake quoted the fragments with
 * @param built The artifacts of the build tree's targets, relative to `build_dir` as `/`-separated paths
 * @return The usage
 */
Usage difference(const json::Value& probe, const json::Value& base, const std::filesystem::path& build_dir,
                 Shell shell = kHostShell, const std::set<std::string>& built = {});

/**
 * @brief Splits a command-line fragment into words.
 *
 * POSIX: quotes and backslash escapes, as a shell reads them. Windows: as `CommandLineToArgvW`
 * reads them, so `_deps\curl-build\lib\libcurl.lib` keeps its backslashes.
 *
 * @param fragment The text
 * @param shell The rules the text is written for
 * @return The words
 */
std::vector<std::string> split_fragment(std::string_view fragment, Shell shell = Shell::Posix);

/**
 * @brief Tells whether a compile flag sets the language standard.
 *
 * A dependency's or probe's standard never reaches cx's own targets, whose standard comes from
 * their package: `-std=` (GCC, Clang, nvcc), `-std:` (cl, as CMake's compile features write it)
 * and `/std:` (cl, as hand-written options write it).
 *
 * @param flag One word of a command line
 * @return Whether the word is a standard flag
 */
bool is_standard_flag(std::string_view flag);

/**
 * @brief Groups link-line words into items, each option with the argument it takes.
 *
 * `-framework`, `-weak_framework`, `-needed_framework` and `-Xlinker` take the next word
 * (`-framework CoreFoundation`, as CMake writes Apple frameworks), so that word is never read as a
 * library file, and items are compared and de-duplicated whole. So are the four words of
 * `-Xlinker -weak_framework -Xlinker Metal`, as CMake writes weak frameworks.
 *
 * @param words The words, as split_fragment() splits them
 * @return The items, in order
 */
std::vector<std::vector<std::string>> link_items(const std::vector<std::string>& words);

} // namespace cx::cmake_external
