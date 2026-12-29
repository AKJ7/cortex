/**
 * @file build.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Building a package: resolve, generate CMake, configure and build.
 */
#pragma once

#include "cx/buildsys/cmake_external.hpp"
#include "cx/buildsys/timings.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/profile.hpp"
#include "cx/resolve/resolver.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace cx {

struct BuildOptions {
    /// `--profile` (`--release` is `release`); resolved against the root's [profile.*].
    std::string profile = "debug";
    std::optional<unsigned> jobs;
    ResolveOptions resolve;
    bool build_tests = false;
    bool build_examples = false;
    bool build_benches = false;
    /// Extra CMake targets to build, e.g. one example for `cx run --example`.
    std::vector<std::string> targets = {};
    /// `--target <triple>`: cross-compile with `[target.<triple>]`.
    std::optional<std::string> platform = std::nullopt;
    /// `cx install --lib`: also generate the install rules of this package's library.
    std::optional<std::string> install_lib = std::nullopt;
    /// In a workspace (`-p`): build only this member and what it needs.
    std::optional<std::string> package = std::nullopt;
    /// `cx check`: configure, then build only generated files and module interfaces.
    bool check_only = false;
    /** With `check_only`: the files that will be checked (nullopt: what checked_sources() finds). */
    std::optional<std::vector<std::filesystem::path>> check_files = std::nullopt;
    /** With `check_only`: tests, examples and benches are checked too (`--all-targets`). */
    bool check_all_targets = false;
    /** `--coverage --include-deps`: instrument every package, not only the root. */
    bool coverage_dependencies = false;
    /** `cx fuzz`: also build the fuzz targets. */
    bool build_fuzz = false;
    /** `cx build --timings`: measure the build and write `target/cx-timings/`. */
    std::optional<timings::Options> timings = std::nullopt;
    /** `SOURCE_DATE_EPOCH` for a reproducible profile; nullopt: the environment's, git's, or 0. */
    std::optional<std::string> source_date_epoch = std::nullopt;
    /** Build here instead of `target/<profile>/` (a feature combination's `target/cx-features/...`). */
    std::optional<std::filesystem::path> output_dir = std::nullopt;
    /** `--deny-warnings` or `CX_DENY_WARNINGS`: the members' warnings are errors. */
    bool deny_warnings = false;
};

/// A package whose targets cx builds: the root package, or a workspace member.
struct BuiltPackage {
    Manifest manifest;
    PackageLayout layout;
    std::vector<std::string> features; // enabled features
};

struct BuildResult {
    Resolution resolution;
    Profile profile;
    Toolchain toolchain;
    std::filesystem::path build_dir;  // CMake binary directory
    std::filesystem::path output_dir; // target/<profile>
    /// The root package, or the workspace members that were built (all, or the `-p` one).
    std::vector<BuiltPackage> packages;
    /** The binaries and libraries built for `packages` (those that exist), sorted. */
    std::vector<std::filesystem::path> outputs = {};
};

/**
 * @brief The sources of a package that `cx check` compiles.
 *
 * @param package The package
 * @param all_targets Also the sources of tests, examples and benches, not only the library's and binaries'
 * @return Absolute, normalized paths
 */
std::set<std::filesystem::path> checked_sources(const BuiltPackage& package, bool all_targets);

/// Resolves dependencies, generates the CMake project, configures it if needed and builds it.
/// `manifest` is the root package, or a workspace's root from workspace_root_manifest().
Result<BuildResult> build(const Manifest &manifest, const BuildOptions &options);

/**
 * @brief Where a test program is. Unlike the other programs, tests stay in the build tree.
 *
 * @param build_dir The build tree, `target/<profile>/cx-ninja` or `target/<profile>/build`
 * @param profile The profile; multi-config generators have a directory for its build type
 * @param package The test's package
 * @param test The test target
 * @param qualify The project is a workspace with several members, so the package is part of the name
 * @return The program's path; the one without a build type's directory if there is no such file
 */
std::filesystem::path test_program_path(const std::filesystem::path& build_dir, const Profile& profile,
                                        std::string_view package, const Target& test, bool qualify);

/// The CMake targets of one member's library and binaries (what `-p` builds), plus its
/// tests, examples or benches when requested.
std::vector<std::string> member_targets(const BuiltPackage &package, const BuildOptions &options, bool workspace);

/**
 * @brief The generator targets a build of some packages needs: theirs and their dependencies'.
 *
 * @param resolution The resolved packages
 * @param packages Names of the packages that are built
 * @param host_tools Whether build-dependencies are built apart, for the host (`--target`)
 * @return `generator_target()` of each package with a `[[generate]]`, sorted
 */
std::vector<std::string> generator_targets(const Resolution& resolution, const std::vector<std::string>& packages,
                                           bool host_tools);

/**
 * @brief Gives the root package, or every workspace member, the profile's `standard`.
 *
 * Dependencies keep their own `package.standard`, as with the other root-only settings.
 *
 * @param resolution The resolution, whose members' manifests change in place
 * @param profile The resolved profile
 * @return Nothing, or an error if the standard is older than a member's or not of its language
 */
Result<void> apply_profile_standard(Resolution &resolution, const Profile &profile);

/**
 * @brief What users of the dependencies cx doesn't build itself get, asked from CMake.
 *
 * Configures the dependencies with their targets, as the Ninja backend does, but builds nothing.
 * The first time is slow.
 *
 * @param resolution The resolution; the root's dev-dependencies count too
 * @param toolchain The toolchain to configure with
 * @param work_dir The directory for the project and its build tree
 * @return Each such dependency's usage by name (none: nothing is configured), or an error when CMake is
 *         missing or fails
 */
Result<std::map<std::string, cmake_external::Usage>>
dependency_usage(const Resolution& resolution, const Toolchain& toolchain, const std::filesystem::path& work_dir);

/// Writes the generated CMake project for a resolution; returns its directory.
Result<std::filesystem::path> generate(const Resolution &resolution);

} // namespace cx
