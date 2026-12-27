/**
 * @file links.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Native library identity (`links`): one build may not contain two copies of a native library.
 *
 * Packages with different names can build the same library (`zlib` and `acme/zlib`). A package says
 * which one it is with `[lib] links`, a declaration or an index entry with `links`. The claims are
 * compared after resolution and never solved around, which would pick surprising versions.
 */
#pragma once

#include "cx/support/error.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace cx {
struct Resolution;
struct ResolvedPackage;
} // namespace cx

namespace cx::links {

/**
 * @brief Whether `name` can be a `links` value: letters, digits, `.`, `_`, `+` and `-`.
 *
 * @param name The value
 * @return True for a valid name
 */
bool is_valid_name(std::string_view name);

/**
 * @brief Where a resolved package comes from: "`zlib` 1.3.1 from the registry".
 *
 * @param package The package
 * @return The text, for messages
 */
std::string describe(const ResolvedPackage& package);

/**
 * @brief The message about a library that comes into one build more than once.
 *
 * @param library The library's name
 * @param copies Where each copy comes from
 * @param advice What to do about it
 * @return The message
 */
std::string clash(std::string_view library, const std::vector<std::string>& copies, std::string_view advice);

/**
 * @brief Checks that no two packages of a build claim the same native library.
 *
 * What the root's targets link and what the build runs on the host (build-dependencies and what they
 * link) are separate builds, so the same library may be in both.
 *
 * @param resolution The resolved graph
 * @return Nothing, or an error that names the packages and the shortest path to each
 */
Result<void> check(const Resolution& resolution);

} // namespace cx::links
