/**
 * @file cmake_gen.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Generating `target/cx/CMakeLists.txt` from a resolution, and the names of its targets.
 */
#pragma once

#include "cx/project/layout.hpp"
#include "cx/resolve/resolver.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cx {

/// The macro defined for an enabled feature: ("my-lib", "std") -> CX_FEATURE_MY_LIB_STD.
std::string feature_macro(std::string_view package, std::string_view feature);

/// Name of the CMake target cx generates for a package's library.
std::string library_target(std::string_view package_name);
/// Name of the CMake target cx generates for the root package's binary.
std::string binary_target(std::string_view package_name);

/// The CMake target of an executable: `cx_<id>_bin` for src/main.*, else
/// `cx_<id>_<kind>_<name>`; tests are `cx_test_<stem>` (with `qualify_tests`, as in a
/// workspace with several members, `cx_test_<id>_<stem>`).
std::string executable_target(std::string_view package, const Target& target, bool qualify_tests = false);

/// Targets that build every test, example and benchmark (none are in the default build).
inline constexpr std::string_view kTestsTarget = "cx_tests";
inline constexpr std::string_view kExamplesTarget = "cx_examples";
inline constexpr std::string_view kBenchesTarget = "cx_benches";
/** Groups the fuzz targets, which only exist in builds with the `fuzz` profile. */
inline constexpr std::string_view kFuzzTarget = "cx_fuzz";
/// What `cx check` builds before checking sources: generated files and
/// module interfaces, never objects of ordinary sources.
inline constexpr std::string_view kCheckTarget = "cx_check_prepare";

/**
 * @brief The target of a package's `[[generate]]` outputs, in both backends.
 *
 * @param package The package's name
 * @return `cx_gen_<id>`
 */
std::string generator_target(std::string_view package);

/// Generates the CMakeLists.txt that builds the root package and all its dependencies.
Result<std::string> generate_cmake(const Resolution& resolution);

/// For a cross build: a CMakeLists.txt with only the build-dependencies
/// (and what they need), so their binaries can be built for the host first.
Result<std::string> generate_host_cmake(const Resolution& resolution);

/**
 * @brief The CMake project of a package's dependencies only, for `cx cmake-provider`.
 *
 * Every dependency's targets, features, links and options are those of a cx build; the
 * root package's targets are left out, and the project is called `cx_dependencies`, so
 * adding it to the user's project with `add_subdirectory()` changes none of its variables.
 *
 * @param resolution The resolved graph
 * @return The CMakeLists.txt text, or an error as `generate_cmake` gives
 */
Result<std::string> generate_provider_cmake(const Resolution& resolution);

/**
 * @brief The CMake project of a Ninja-backend build's plain CMake dependencies.
 *
 * The same preamble and `add_subdirectory()` as the generated project, plus an executable per
 * dependency that links it (cmake_external::probe_target()) and one that links nothing.
 *
 * @param resolution The resolved graph
 * @return The CMakeLists.txt text, or an error for an invalid option
 */
Result<std::string> generate_external_cmake(const Resolution& resolution);

/// The CMake cache variable a host build passes a build-dependency's binary in.
std::string host_bin_variable(std::string_view package, std::string_view binary);

/// Where a build-dependency's binary is built: `<build dir>/cx_tools/<package>/`.
inline constexpr std::string_view kToolsDir = "cx_tools";

/// Every build-dependency of the resolution (root's and packages'), sorted.
std::vector<std::string> build_tools(const Resolution& resolution);

/**
 * @brief The `cx_test_cases.cmake` script that lists a test program's cases when ctest runs.
 *
 * Both backends write it into their build tree; it defines `cx_list_test_cases()`.
 *
 * @return The script's text
 */
std::string_view test_cases_script();

} // namespace cx
