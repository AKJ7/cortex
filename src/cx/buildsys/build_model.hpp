/**
 * @file build_model.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief What both build backends need from a resolution: every package's layout, and which
 *        of a library's dependencies are part of its interface.
 *
 * `cmake_gen` writes these decisions as CMake, `ninja_gen` as compile and link commands;
 * keeping them here means the two backends never disagree about them.
 */
#pragma once

#include "cx/project/layout.hpp"
#include "cx/resolve/resolver.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace cx::build_model {

/**
 * @brief Scans the layout of the root (or the workspace's members) and every native dependency.
 *
 * Generated sources (`[[generate]]`) are added to each layout.
 *
 * @param resolution The resolved graph
 * @param with_root Whether to scan the root package too (not for `cx cmake-provider`)
 * @return The layouts by package name, or an error from scanning one
 */
Result<std::map<std::string, PackageLayout>> scan_layouts(const Resolution& resolution, bool with_root = true);

/**
 * @brief The dependencies of a package's library that are part of its interface.
 *
 * A dependency is public when it says `public = true`, private with `public = false`, and
 * otherwise public only when the package's `include/` headers include one of its headers.
 * With `warn`, a package that relies on that guess is told to say so in its cx.toml.
 *
 * @param resolution The resolved graph
 * @param manifest The package's manifest
 * @param layout Its layout
 * @param deps Its resolved dependencies
 * @param warn Whether to warn about guessed public dependencies (members)
 * @return The public dependencies' names, or an error from reading the headers
 */
Result<std::set<std::string>> public_dependencies(const Resolution& resolution, const Manifest& manifest,
                                                  const PackageLayout& layout, const std::vector<std::string>& deps,
                                                  bool warn);

} // namespace cx::build_model
