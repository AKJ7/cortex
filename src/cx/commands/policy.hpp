/**
 * @file policy.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `[policy]` (roadmap 53): checking a resolution's packages against licenses,
 *        sources and denied packages, for `cx audit`.
 *
 * The check reads the SBOM's components (`sbom::components`), so licenses come from the
 * same places as in `cx sbom`: the declaration's `license`, the package's cx.toml, or its
 * index entry. It never resolves or changes cx.lock.
 */
#pragma once

#include "cx/commands/sbom.hpp"
#include "cx/project/manifest.hpp"

#include <optional>
#include <string>
#include <vector>

namespace cx::policy {

/** @brief One way a package breaks the policy. */
struct Violation {
    enum class Kind {
        /** Its license expression isn't satisfied by `licenses`. */
        License,
        /** It has no license (`unlicensed`). */
        Unlicensed,
        /** Its license isn't a valid SPDX expression. */
        InvalidLicense,
        /** Its source matches none of `sources`. */
        Source,
        /** It matches an entry of `deny`. */
        Denied,
    };
    Kind kind;
    std::string package;
    std::optional<std::string> version;
    sbom::Scope scope = sbom::Scope::Normal;
    /** What's wrong, e.g. "GPL-3.0-only is not in `policy.licenses`". */
    std::string reason;
    /** A warning (`unlicensed = "warn"`), not a failure. */
    bool warning = false;
    /** The `[[policy.exception]]` that would allow it, as TOML; empty when there's none (`deny`). */
    std::string exception;
};

/** @brief The result of a check. */
struct Report {
    /** Sorted by package, then kind. */
    std::vector<Violation> violations;
    /** Exceptions that matched no violation, as `package` names, for warnings. */
    std::vector<std::string> unused_exceptions;
    /** How many packages were checked. */
    std::size_t checked = 0;
};

/**
 * @brief Checks packages against a policy.
 *
 * Packages found in the environment (system, vcpkg) have no source to check. Path packages
 * inside the workspace (`path+` ids without `..`) always pass the source rule, and
 * workspace members aren't checked at all.
 *
 * @param spec The root's `[policy]`
 * @param components The resolution's packages, with dev- and build-dependencies
 * @param members The workspace's members (skipped); empty outside a workspace
 * @return The violations and unused exceptions
 */
Report check(const PolicySpec& spec, const std::vector<sbom::Component>& components,
             const std::vector<std::string>& members = {});

/**
 * @brief Tells whether a `deny` entry matches a package.
 *
 * @param entry `name` or `name@<requirement>`
 * @param name The package's name
 * @param version Its version; a requirement never matches a package without one
 * @return Whether the entry denies the package
 */
bool denies(std::string_view entry, std::string_view name, const std::optional<std::string>& version);

} // namespace cx::policy
