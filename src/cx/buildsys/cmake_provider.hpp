/**
 * @file cmake_provider.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief cx dependencies in plain CMake projects (roadmap 68): `cx cmake-provider`'s
 *        `target/cx/provider/`, and the files `cx init --cmake-preset` writes.
 *
 * A project keeps its CMakeLists.txt and adds a cx.toml with `build = "cmake"` that only
 * declares dependencies. `cx cmake-provider` resolves them (writing cx.lock), fetches
 * them, writes their CMake (`cmake_gen`'s provider mode) to
 * `target/cx/provider/CMakeLists.txt`, and a `provider.cmake` that CMake includes through
 * `CMAKE_PROJECT_TOP_LEVEL_INCLUDES`. That file registers a dependency provider (CMake
 * 3.24+): `find_package()` and `FetchContent_MakeAvailable()` of a name cx resolved add
 * the dependencies' project once and report the package found, with the same
 * `<name>::<name>` targets a cx build has; other names fall through to CMake's own search.
 * `provider.cmake` records cx.toml's and cx.lock's hashes and runs `cx cmake-provider`
 * again when they change, the one place CMake calls cx.
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cx {
struct Resolution;
struct Manifest;
struct Toolchain;
} // namespace cx

namespace cx::cmake_provider {

/** @brief What `provider.cmake` needs to know. */
struct Script {
    /** The project's directory (where cx.toml is). */
    std::filesystem::path root;
    /** `target/cx/provider/`, which has the dependencies' CMakeLists.txt. */
    std::filesystem::path provider_dir;
    /** The cx that wrote the file, run again when cx.toml or cx.lock change. */
    std::filesystem::path cx_program;
    /** SHA-256 of cx.toml, in hex. */
    std::string manifest_hash;
    /** SHA-256 of cx.lock, in hex ("" when there is none). */
    std::string lock_hash;
    /** The names cx answers `find_package()` for, lowercase, with the version each provides ("" if none). */
    std::map<std::string, std::string> packages;
    /** Variables to set before adding the dependencies' project (vcpkg's prefix, the artifact cache). */
    std::vector<std::pair<std::string, std::string>> variables;
    /** `--features` and the like, passed on when `provider.cmake` runs cx again. */
    std::vector<std::string> arguments;
};

/**
 * @brief The names `find_package()` may ask for each resolved package cx builds.
 *
 * A package answers to its name and its identifier (`my-lib`, `my_lib`), ignoring case,
 * and to the namespaces of its `targets` (`GTest::gtest` -> `gtest`). System and vcpkg
 * packages aren't cx's to provide: they fall through to CMake's own search.
 *
 * @param resolution The resolved graph
 * @return Lowercase names, with the version of the package that provides each
 */
std::map<std::string, std::string> provided_packages(const Resolution& resolution);

/**
 * @brief `-D<KEY>=<VALUE>` arguments as (key, value) pairs, for `set()` lines.
 *
 * @param arguments The configure arguments (others are skipped)
 * @return The pairs, in order
 */
std::vector<std::pair<std::string, std::string>> variables_from_arguments(const std::vector<std::string>& arguments);

/**
 * @brief The text of `provider.cmake`.
 *
 * @param script What it needs
 * @return The CMake script
 */
std::string provider_script(const Script& script);

/**
 * @brief Writes `target/cx/provider/CMakeLists.txt` and `provider.cmake` for a resolved package.
 *
 * Runs what a build runs before configuring for the dependencies (vcpkg ports, make and
 * SCons), whose results become variables of `provider.cmake`.
 *
 * @param resolution The package's resolved dependencies (cx.lock already written)
 * @param toolchain The toolchain, for vcpkg's triplet
 * @param arguments Options to pass on when `provider.cmake` runs cx again
 * @return The path of `provider.cmake`, or an error when generating or preparing fails
 */
Result<std::filesystem::path> write(const Resolution& resolution, const Toolchain& toolchain,
                                    const std::vector<std::string>& arguments);

/** @brief The name of the file `cx init --cmake-preset` writes next to CMakeLists.txt. */
inline constexpr std::string_view kBootstrapName = "cx-provider.cmake";

/**
 * @brief The text of `cx-provider.cmake`: runs `cx cmake-provider` when `target/cx/provider/`
 *        doesn't exist yet (a fresh clone), then includes its `provider.cmake`.
 *
 * @return The CMake script
 */
std::string bootstrap_script();

/**
 * @brief `CMakePresets.json` with a configure preset named `cx` that includes `cx-provider.cmake`.
 *
 * @param existing The current file's text, or nullopt for a new file
 * @return The new text; nullopt when the file already has a `cx` preset; an error when it isn't JSON
 */
Result<std::optional<std::string>> presets_with_cx(const std::optional<std::string>& existing);

} // namespace cx::cmake_provider
