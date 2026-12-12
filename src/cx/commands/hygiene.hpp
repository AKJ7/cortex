/**
 * @file hygiene.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Unused dependencies and feature combinations (roadmap 67): `--unused-deps`,
 *        `--each-feature` and `--feature-powerset` of `cx check`, `cx build` and `cx test`.
 *
 * A dependency is used when any file of the package includes one of its headers; the scan
 * is textual, so an include behind `#if CX_FEATURE_...` counts, and it errs toward "used".
 * Dependencies whose headers cx can't see (system and vcpkg packages, libraries without
 * headers) are never reported. Feature sets come from the package's `[features]` and
 * optional dependencies, with features that only enable other features folded away.
 */
#pragma once

#include "cx/buildsys/visibility.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cx::hygiene {

/** @brief A combination of features to build: none (`--no-default-features`), some, or all. */
struct FeatureSet {
    /** The features, sorted; with `all` unused. */
    std::vector<std::string> features = {};
    /** `--all-features`. */
    bool all = false;

    bool operator==(const FeatureSet&) const = default;
};

/** @brief Which feature sets to build. */
enum class Combinations { EachFeature, Powerset };

/**
 * @brief The features worth combining: `[features]` (except `default`) and optional
 *        dependencies, without features that only enable other features.
 *
 * @param manifest The package
 * @return The features, sorted
 */
std::vector<std::string> leaf_features(const Manifest& manifest);

/**
 * @brief The feature sets to build, in order: none, then the combinations, then all.
 *
 * `--each-feature` gives each leaf feature on its own; the powerset gives every subset of
 * at most `depth` leaf features (all of them without a depth). Sets that enable the same
 * features once implied ones are followed, and the sets in `[package.metadata.cx]
 * skip-feature-sets`, are left out.
 *
 * @param manifest The package
 * @param combinations Each feature or the powerset
 * @param depth The largest set the powerset makes; nullopt: no limit
 * @return The sets
 */
std::vector<FeatureSet> feature_sets(const Manifest& manifest, Combinations combinations,
                                     std::optional<std::size_t> depth);

/**
 * @brief The features a set turns on, following what each feature enables.
 *
 * @param manifest The package
 * @param set The set
 * @return The package's own features that end up on, sorted (optional dependencies included)
 */
std::vector<std::string> enabled_features(const Manifest& manifest, const FeatureSet& set);

/**
 * @brief The command-line flags that select a set: `--no-default-features [--features a,b]` or `--all-features`.
 *
 * @param set The set
 * @return The flags as one string
 */
std::string flags(const FeatureSet& set);

/**
 * @brief The feature selection a set means, for `ResolveOptions` or a workspace member.
 *
 * @param set The set
 * @return The selection
 */
FeatureSelection selection(const FeatureSet& set);

/**
 * @brief The paths every file of a package includes: `include/`, `src/`, `tests/`,
 *        `examples/`, `benches/`, `fuzz/`, `[build] include-dirs` and `extra_dirs` (generated sources).
 *
 * @param manifest The package
 * @param extra_dirs More directories to scan
 * @return The included paths, sorted and unique, or an error when a file can't be read
 */
Result<std::vector<std::string>> package_includes(const Manifest& manifest,
                                                  const std::vector<std::filesystem::path>& extra_dirs);

/** @brief A dependency no file of the package seems to include. */
struct Unused {
    std::string name;
    /** Where it is declared: "dependencies", "dev-dependencies", "target.'cfg(unix)'.dependencies". */
    std::string section;
};

/**
 * @brief The declared dependencies that none of `includes` belongs to.
 *
 * Build-dependencies are never linked, so they aren't checked; neither are the names in
 * `[package.metadata.cx] used-dependencies`, nor dependencies without an entry in
 * `headers` or whose headers aren't known (`has_known_headers`).
 *
 * @param manifest The package
 * @param includes What its files include (`package_includes`)
 * @param headers Each resolved dependency's headers, by name
 * @return The unused ones, in declaration order
 */
std::vector<Unused> unused_dependencies(const Manifest& manifest, const std::vector<std::string>& includes,
                                        const std::map<std::string, visibility::DependencyHeaders>& headers);

/**
 * @brief The warning for an unused dependency, with how to remove it or keep it.
 *
 * @param package The package's name
 * @param unused The dependency
 * @return The message for `term::warn`
 */
std::string unused_message(const std::string& package, const Unused& unused);

} // namespace cx::hygiene
