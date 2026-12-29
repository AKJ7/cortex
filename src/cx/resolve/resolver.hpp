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

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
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
    /** The native library it provides: its cx.toml's `[lib] links`, else the declaration's, else its index entry's. */
    std::optional<std::string> links = std::nullopt;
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

namespace registry {
struct Staging;
}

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
    /** `--exclude-newer`: replaces the root's `resolver.exclude-newer` for this run. */
    std::optional<ResolverTime> exclude_newer = std::nullopt;
    /** `--cooldown`: replaces the root's `resolver.cooldown` for this run (`0` turns it off). */
    std::optional<ResolverTime> cooldown = std::nullopt;
    /** "Now" for the cooldown, in Unix seconds; nullopt: time::now(). */
    std::optional<std::int64_t> now = std::nullopt;
    /**
     * Fail when two packages claim the same native library (`links`). Off for commands that take every
     * platform and feature at once (`cx fetch`, `cx vendor`, the policy): no build contains all of it.
     */
    bool check_links = true;
    /** Refuse hosted-only registry packages in a freestanding build (set by builds; showing the graph is fine). */
    bool check_freestanding = false;
    /** Versions about to be published, laid over their registry's index (`cx publish --workspace`). */
    std::shared_ptr<const registry::Staging> staging = nullptr;
};

/**
 * @brief Which versions `exclude-newer` and `cooldown` leave out, from the root's `[resolver]` and the options.
 */
struct DateFilter {
    std::optional<ResolverTime> exclude_newer;
    std::optional<ResolverTime> cooldown;
    std::int64_t now = 0;

    /**
     * @brief The filter of a resolution: the options' settings, else the root's.
     *
     * @param root The root manifest (the workspace's synthetic root)
     * @param options The resolution's options
     * @return The filter
     */
    static DateFilter of(const Manifest& root, const ResolveOptions& options);

    /** @brief Whether the filter can leave anything out. */
    [[nodiscard]] bool active() const { return exclude_newer.has_value() || (cooldown && cooldown->seconds > 0); }

    /**
     * @brief Why a version published at `published` is left out.
     *
     * Versions without a date are never left out. `exempt_cooldown` is for versions that cx.lock
     * already has: a cooldown only delays upgrades, it never takes back what was chosen.
     *
     * @param published When the version was published, if the index says
     * @param exempt_cooldown Ignore the cooldown
     * @return The reason ("published 2026-11-30T12:00:00Z, cooldown 7d"), or nullopt when it is a candidate
     */
    [[nodiscard]] std::optional<std::string> excludes(std::optional<std::int64_t> published,
                                                      bool exempt_cooldown = false) const;
};

/// Solves versions for the full dependency graph of `root` (PubGrub), fetches the
/// selected sources and writes cx.lock if it changed.
Result<Resolution> resolve(const Manifest& root, const ResolveOptions& options = {});

/// Solves versions only: no sources fetched, cx.lock left as it is (`cx outdated`).
/// With `options.update`, cx.lock is ignored, as `cx update` would; otherwise locked
/// versions are preferred. Returns the version of every package except the root.
Result<std::map<std::string, Version>> solve_versions(const Manifest& root, const ResolveOptions& options = {});

} // namespace cx
