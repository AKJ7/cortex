/**
 * @file resolver.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Resolving a manifest's dependencies into a `Resolution` and `cx.lock`.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/resolve/semver.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cx {

/// A dependency after version solving, with its sources on disk.
struct ResolvedPackage {
    enum class Kind {
        Native,    // a cx package (has cx.toml); cx generates its targets
        CMake,     // a plain CMake project, added with add_subdirectory()
        System,    // found with find_package()
        Vcpkg,     // installed by vcpkg, then found with find_package()
        Configure, // built with its `configure` script and make (an ExternalProject)
        SCons,     // built with SCons (an ExternalProject)
        Conan,     // installed by Conan, then found with find_package()
        Xmake,     // installed by xrepo, linked as an imported target made from `xrepo fetch`
    };

    /// Found with find_package(): no sources of its own, never in the solver or cx.lock.
    [[nodiscard]] bool is_external() const {
        return kind == Kind::System || kind == Kind::Vcpkg || kind == Kind::Conan || kind == Kind::Xmake;
    }
    /// Built by its own build system outside CMake (configure or SCons).
    [[nodiscard]] bool is_foreign_build() const { return kind == Kind::Configure || kind == Kind::SCons; }

    std::string name;
    Kind kind = Kind::Native;
    Dependency declaration;              // how it was declared (source, targets, options, system info)
    std::filesystem::path source_dir;    // all but System / Vcpkg
    std::optional<Manifest> manifest;    // Native
    std::vector<std::string> dependencies; // direct dependency names
    std::vector<std::string> build_dependencies = {}; // whose binaries its generators run
    bool dev_only = false;               // only reachable through the root's [dev-dependencies]
    std::optional<std::string> commit;   // git packages
    std::optional<Version> version;      // selected version (not for system packages)
    std::vector<std::string> features;   // enabled features (sorted)
    /// Options ("KEY=VALUE") that enabled features set (plain CMake, configure and SCons packages).
    std::vector<std::string> feature_options = {};
    /** The SPDX license expression: the declaration's `license`, else its cx.toml's, else its index entry's. */
    std::optional<std::string> license = std::nullopt;
};

struct Resolution {
    Manifest root;
    std::vector<std::string> root_dependencies;     // names
    std::vector<std::string> root_dev_dependencies; // names
    std::vector<std::string> root_build_dependencies = {}; // names
    std::vector<std::string> root_features;         // enabled features of the root package
    /// All packages in dependency order (a package appears after everything it depends on).
    std::vector<ResolvedPackage> packages;
    Lockfile lockfile;

    [[nodiscard]] const ResolvedPackage* find(std::string_view name) const;
};

/// Which features of the root package to build (`--features`, `--no-default-features`,
/// `--all-features`). Version solving always considers all of them, so cx.lock does
/// not depend on this choice.
struct FeatureSelection {
    std::vector<std::string> features = {};
    bool no_default_features = false;
    bool all_features = false;
};

struct ResolveOptions {
    /// Ignore cx.lock entirely: newest versions, git refs re-resolved (`cx update`).
    bool update = false;
    /// Ignore cx.lock only for these packages (`cx update fmt`).
    std::vector<std::string> update_packages = {};
    /// Fail instead of changing cx.lock.
    bool locked = false;
    /// Prefer the lowest allowed versions (`cx update --resolution=lowest`).
    bool lowest = false;
    FeatureSelection features = {};
    /// The `--target` triple that platform-specific dependencies are chosen for
    ///; nullopt: the host. Solving ignores it, so cx.lock doesn't depend on it.
    std::optional<std::string> platform = std::nullopt;
    /// Use the dependencies of every platform (`cx vendor`).
    bool all_platforms = false;
    /** Use this lockfile instead of reading cx.lock (`cx lock` after a merge). */
    std::optional<Lockfile> lockfile = std::nullopt;
    /** More versions to prefer, after the locked ones: the other side of a lockfile merge. */
    std::vector<LockedPackage> lock_alternatives = {};
    /** `cx update NAME --precise VERSION`: this package at exactly this version (a constraint, never an edge). */
    std::optional<std::pair<std::string, Version>> precise = std::nullopt;
};

/// Solves versions for the full dependency graph of `root` (PubGrub), fetches the
/// selected sources and writes cx.lock if it changed.
Result<Resolution> resolve(const Manifest& root, const ResolveOptions& options = {});

/// Solves versions only: no sources fetched, cx.lock left as it is (`cx outdated`).
/// With `options.update`, cx.lock is ignored, as `cx update` would; otherwise locked
/// versions are preferred. Returns the version of every package except the root.
Result<std::map<std::string, Version>> solve_versions(const Manifest& root, const ResolveOptions& options = {});

} // namespace cx
