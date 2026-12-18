/**
 * @file upgrade.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx upgrade`: raising registry requirements in cx.toml to newer releases.
 *
 * The versions come from `cx outdated`'s rows, so the two commands never disagree: the
 * compatible version is what `cx update` would pick, the latest the newest release that isn't
 * yanked (or a pre-release, unless one is in use). The command itself (cli.cpp) edits the
 * manifests through `set_dependency_requirement`, then resolves again.
 */
#pragma once

#include "cx/commands/discover.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::upgrade {

/** @brief A registry requirement written in a cx.toml, which `cx upgrade` may change. */
struct Declaration {
    /** The cx.toml it is written in. */
    std::filesystem::path manifest;
    /** Its table: `dependencies`, `dev-dependencies`, `target.'cfg(unix)'.dependencies`, `workspace.dependencies`... */
    std::string section;
    /** The workspace member that declares it, or "" (outside a workspace, or `[workspace.dependencies]`). */
    std::string member;
    std::string name;
    /** The requirement as written. */
    std::string requirement;
};

/** @brief One requirement `cx upgrade` raises, or would raise with `--incompatible`. */
struct Change {
    Declaration declaration;
    /** The new requirement. */
    std::string requirement;
    /** The new version is outside the old requirement (a major version for `^`). */
    bool incompatible = false;
};

/** @brief What to upgrade. */
struct Options {
    /** The dependencies named on the command line; empty: all of them. */
    std::vector<std::string> names = {};
    /** `--incompatible`: also move to releases the requirement doesn't allow. */
    bool incompatible = false;
};

/** @brief The result of planning: what changes, and what `--incompatible` would change too. */
struct Plan {
    std::vector<Change> changes = {};
    /** Incompatible upgrades not applied (only without `--incompatible`). */
    std::vector<Change> held_back = {};
};

/**
 * @brief The registry requirements a package declares itself, with the tables they're in.
 *
 * Dependencies inherited with `workspace = true` aren't listed (their requirement is the
 * workspace's); a workspace root's `[workspace.dependencies]` are, with an empty member.
 *
 * @param manifest The package (or a workspace's root manifest)
 * @param member The member name to record ("" outside a workspace)
 * @return The declarations, in the manifest's order
 */
std::vector<Declaration> declarations(const Manifest& manifest, const std::string& member);

/**
 * @brief Rewrites a requirement so that its lowest allowed version is `target`.
 *
 * `^`, `~`, `>=` and bare versions keep their operator (`^10.1` to `^10.2.1`). Pinned
 * requirements (`=1.2.3`), upper bounds (`<2`, `<=2`, `>1`) and lists (`>=1, <2`) change only
 * when `named`: a list keeps its upper bound when `target` fits it, anything else becomes
 * `^<target>` (or `=<target>` for a pin). Wildcards (`*`, `1.*`) never change.
 *
 * @param requirement The requirement as written
 * @param target The version it should start at
 * @param named Whether the dependency was named on the command line
 * @return The new requirement, nullopt when it stays (also when it would allow the same
 *         versions), or an error for a requirement that doesn't parse
 */
Result<std::optional<std::string>> raise_requirement(std::string_view requirement, const Version& target, bool named);

/**
 * @brief Decides what `cx upgrade` changes.
 *
 * A declaration moves to the compatible version; with `options.incompatible`, to the latest
 * release when the requirement doesn't allow it. Without it, such upgrades are listed in
 * `held_back`.
 *
 * @param declarations What cx.toml files declare
 * @param rows `cx outdated`'s rows for the same packages (depth 1)
 * @param options Names and `--incompatible`
 * @return The plan, or an error for a requirement that doesn't parse
 */
Result<Plan> plan(const std::vector<Declaration>& declarations, const std::vector<discover::OutdatedRow>& rows,
                  const Options& options);

} // namespace cx::upgrade
