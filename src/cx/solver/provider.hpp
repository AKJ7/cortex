/**
 * @file provider.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The interface through which the solver asks for versions and dependencies.
 */
#pragma once

#include "cx/resolve/semver.hpp"
#include "cx/resolve/version_set.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cx::solver {

/// Interned package name. The provider assigns ids; kRoot is the package being built.
using PackageId = std::uint32_t;
inline constexpr PackageId kRoot = 0;

struct Requirement {
    PackageId package;
    VersionSet versions;
    /// If set, the requirement only applies when this package is selected too
    /// (`dep?/feature`): "if `when` is selected, `package` must be in `versions`".
    std::optional<PackageId> when = std::nullopt;
    /** Set when `versions` isn't what the dependent asks for: what replaced it, for failure reports. */
    std::string origin = {};
};

/**
 * @brief A restriction on a package's versions from outside the graph (`[resolver.constraints]`,
 *        `cx update --precise`).
 *
 * Versions outside `allowed` are never chosen, but the constraint never makes the package a
 * dependency of anything.
 */
struct Constraint {
    VersionSet allowed;
    /** What set it, for failure reports: "`[resolver.constraints] zlib` in cx.toml". */
    std::string origin;
};

/// Where the solver gets package data from. Tests use an in-memory implementation;
/// cx uses registry::Provider (index + git + path + lockfile).
class DependencyProvider {
public:
    DependencyProvider() = default;
    DependencyProvider(const DependencyProvider&) = delete;
    DependencyProvider& operator=(const DependencyProvider&) = delete;
    virtual ~DependencyProvider() = default;

    /// All candidate versions, newest first. Yanked and pre-release versions the
    /// user did not ask for are already filtered out.
    virtual Result<std::vector<Version>> versions(PackageId package) = 0;

    /// Dependencies of one exact version. An error (e.g. a failed fetch) aborts the
    /// solve; it is not treated as "no solution".
    virtual Result<std::vector<Requirement>> dependencies(PackageId package, const Version& version) = 0;

    /// The versions to try first, in order, if they are allowed (normally the locked one;
    /// after a lockfile merge, both sides' versions).
    virtual std::vector<Version> preferred(PackageId package) = 0;

    /// Without a preferred version: which of the allowed versions (in the order they
    /// would be tried) to pick instead of the first, e.g. the newest that fits the root's
    /// language standard. nullopt: the first.
    virtual std::optional<Version> choose(PackageId /*package*/, const std::vector<Version>& /*allowed*/) {
        return std::nullopt;
    }

    /**
     * @brief The constraints on a package's versions, asked once per package when it first
     *        appears in the graph.
     *
     * @param package The package
     * @return Its constraints; none by default
     */
    [[nodiscard]] virtual std::vector<Constraint> constraints(PackageId /*package*/) const { return {}; }
    /// Try the lowest allowed version instead of the newest (`--resolution=lowest`).
    [[nodiscard]] virtual bool prefer_lowest() const { return false; }

    [[nodiscard]] virtual std::string name(PackageId package) const = 0;

    /// An optional hint printed under a failure report that mentions this package.
    [[nodiscard]] virtual std::optional<std::string> note(PackageId /*package*/) const { return std::nullopt; }
};

} // namespace cx::solver
