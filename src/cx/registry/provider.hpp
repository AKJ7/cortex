/**
 * @file provider.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The solver's view of registry, git and path sources.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/registry/index.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/solver/pubgrub.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cx::registry {

/// Feeds the solver from cx's dependency sources: registry indexes, git repositories
/// and local paths, preferring the versions pinned in cx.lock.
///
/// Every dependency name has exactly one source in a resolution. A git or path
/// dependency declared by the root manifest overrides every other declaration of
/// that name; otherwise all declarations must agree (see the design doc §4.2).
/// So does a root Conan or xmake dependency with an exact version: the
/// solver sees it as a package with that one version and no dependencies, so other
/// packages' ranges must still contain it, and materialize() turns it back into the
/// external package, which never enters cx.lock.
///
/// Features are modeled as extra solver packages: "fmt[color]" has the same versions
/// as fmt, and fmt[color] v depends on fmt =v plus whatever `color` enables (§10).
/// Version solving considers every feature of the root, so cx.lock does not depend
/// on --features; materialize() then activates only the requested ones.
class Provider final : public solver::DependencyProvider {
public:
    /**
     * @brief A provider for one resolution.
     *
     * @param root The root manifest (a workspace's synthetic root)
     * @param lock The lockfile whose versions are preferred (empty for `cx update`)
     * @param options The resolution's options
     * @param previous cx.lock as it is on disk, even for `cx update`: a cooldown never takes back its versions
     */
    Provider(const Manifest& root, Lockfile lock, ResolveOptions options, Lockfile previous = {});

    Result<std::vector<Version>> versions(solver::PackageId package) override;
    Result<std::vector<solver::Requirement>> dependencies(solver::PackageId package, const Version& version) override;
    std::vector<Version> preferred(solver::PackageId package) override;
    std::optional<Version> choose(solver::PackageId package, const std::vector<Version>& allowed) override;
    [[nodiscard]] bool prefer_lowest() const override { return options_.lowest; }
    [[nodiscard]] std::string name(solver::PackageId package) const override;
    [[nodiscard]] std::optional<std::string> note(solver::PackageId package) const override;
    [[nodiscard]] std::vector<solver::Constraint> constraints(solver::PackageId package) const override;

    /**
     * @brief The packages with versions `exclude-newer` couldn't judge, because their index entries have no date.
     *
     * @return Their names, sorted; empty without `exclude-newer`
     */
    [[nodiscard]] std::vector<std::string> undated() const;

    /// Activates the requested features, fetches the sources of the active packages and
    /// builds the Resolution and its lockfile (which covers every selected package).
    Result<Resolution> materialize(const solver::Solution& solution);

private:
    /// The dependency information of one version of a package.
    struct Meta {
        std::vector<Dependency> dependencies;
        std::vector<Dependency> dev_dependencies; // root only
        std::map<std::string, std::vector<std::string>> features;
        bool has_features = true; // plain CMake projects have none
        std::vector<Dependency> build_dependencies = {}; // run, never linked

        [[nodiscard]] const Dependency* find(std::string_view dep) const;
        [[nodiscard]] bool defines(std::string_view feature) const;
        [[nodiscard]] std::vector<std::string> items(std::string_view feature) const;
    };

    struct Package {
        std::string name;

        // Feature packages ("fmt[color]") point at their base package.
        std::optional<solver::PackageId> base;
        std::string feature;

        // Base packages.
        std::optional<Dependency> declaration; // the declaration that decides the source
        std::string source;                    // lockfile source id
        solver::PackageId declared_by = solver::kRoot;
        bool root_override = false;            // git/path declared by the root manifest
        /** The root's Conan or xmake declaration stands in for this name. */
        bool external_override = false;
        bool allow_prerelease = false;         // the root asked for a pre-release of it
        Index* index = nullptr;                // registry packages
        bool missing_from_registry = false;    // the index has no entry for it
        bool standard_filtered = false;        // `deny` left out versions that need a newer standard
        bool cx_version_filtered = false;      // `deny` left out versions that need a newer cx
        /** Why the newest version `exclude-newer` or `cooldown` left out was left out, for reports. */
        std::optional<std::string> date_excluded = std::nullopt;
        /** `exclude-newer` saw versions without a publication date. */
        bool undated = false;

        // Git and path packages have exactly one candidate.
        bool located = false;
        std::filesystem::path dir;
        std::optional<Manifest> manifest; // the source has a cx.toml
        BuildSystem build_system = BuildSystem::CMake; // without a cx.toml: how it is built
        std::optional<std::string> commit;
        Version single_version;

        std::map<std::string, std::vector<solver::Requirement>> dependency_cache; // by version
        std::map<std::string, Meta> meta_cache;                                    // by version
    };

    const Manifest& root_;
    Lockfile lock_;
    ResolveOptions options_;
    Lockfile previous_;
    DateFilter dates_;
    std::vector<Package> packages_;        // index = PackageId; [0] is the root
    std::map<std::string, Index> indexes_; // by URL
    /** The root's Conan and xmake dependencies with an exact version, by name. */
    std::map<std::string, std::pair<Dependency, Version>> external_overrides_;

    solver::PackageId intern(const std::string& name);
    solver::PackageId feature_package(solver::PackageId base, const std::string& feature);
    Result<Index*> index_for(const std::optional<std::string>& registry);
    Result<std::string> source_id(const Dependency& dep);
    Result<solver::PackageId> declare(const Dependency& dep, solver::PackageId by);
    Result<void> locate(solver::PackageId package);
    Result<const IndexVersion*> index_entry(solver::PackageId package, const Version& version);
    Result<const std::vector<IndexVersion>*> index_versions(solver::PackageId package);
    Result<std::vector<Version>> base_versions(solver::PackageId package);
    Result<Meta> meta(solver::PackageId package, const Version& version);
    Result<bool> has_default_feature(solver::PackageId package);

    /// Declares `deps` (fetching their index files in parallel) and appends the
    /// requirements they imply, including their requested and default features.
    Result<void> require(std::vector<solver::Requirement>& out, const std::vector<const Dependency*>& deps,
                         solver::PackageId by);
    Result<std::vector<solver::Requirement>> compute_dependencies(solver::PackageId package,
                                                                  const Version& version);
    void prefetch(const std::vector<solver::PackageId>& packages);
    void lookahead(const std::vector<solver::PackageId>& ids, const std::vector<const Dependency*>& deps);

    /** Whether `name` was selected as a stand-in for the root's Conan or xmake declaration. */
    [[nodiscard]] bool is_external_override(const std::string& name) const;
    [[nodiscard]] const LockedPackage* locked(const Package& pkg) const;
    /** The same, for a package of the registry `source`. */
    [[nodiscard]] const LockedPackage* locked(const std::string& name, const std::string& source) const;
    /** Which revision of a version to use: cx.lock's, else the newest that isn't yanked or too new for a cooldown. */
    [[nodiscard]] const IndexVersion& choose_revision(const std::string& name, const std::string& source,
                                                      std::span<const IndexVersion> revisions) const;
    /** Whether `version` of `pkg` is pinned by cx.lock or, after a merge, by the other side. */
    [[nodiscard]] bool pinned(const Package& pkg, const Version& version) const;
    /// Whether a version needs a newer language standard than the root allows.
    [[nodiscard]] bool too_new(std::optional<std::string_view> language, std::optional<int> standard) const;
    /** Whether a version needs a newer cx than this one, unless `allow`. */
    [[nodiscard]] bool needs_newer_cx(const IndexVersion& version) const;
    /// "C++17": the newest standard dependencies may need.
    [[nodiscard]] std::string ceiling_name() const;
    /** The versions a declaration allows: its requirement, or the root's `[resolver.overrides]` for its name. */
    [[nodiscard]] VersionSet range_of(const Dependency& dep) const;
    /** What replaced a declaration's requirement, for failure reports; "" when nothing did. */
    [[nodiscard]] std::string origin_of(const Dependency& dep) const;
};

} // namespace cx::registry
