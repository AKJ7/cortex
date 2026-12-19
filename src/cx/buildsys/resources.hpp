/**
 * @file resources.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `[[resource]]`: the generated `<package>/resources.h(pp)` that finds a package's files at run time.
 *
 * `cx build` copies a package's resources next to its programs (a dependency's into a
 * directory named after it), `cx install` into `<prefix>/share/<package>/`, and `cx dist`
 * keeps that `share/` beside the programs at the archive's top. The header's
 * `<id>_resource_dir()` (C) and `<id>::resource_dir()` (C++) look in those places, relative
 * to the running program, so neither a build tree nor an install prefix is ever compiled in.
 */
#pragma once

#include "cx/project/manifest.hpp"

#include <string>
#include <string_view>

namespace cx::resources {

/**
 * @brief The environment variable that overrides where a package's resources are.
 *
 * @param package The package's name
 * @return `<ID>_RESOURCE_DIR`, e.g. `MY_APP_RESOURCE_DIR`
 */
std::string override_variable(std::string_view package);

/**
 * @brief The file name of the generated header, below `<package>/`.
 *
 * @param language The package's language
 * @return `resources.h` for C, `resources.hpp` for C++
 */
std::string_view header_name(Language language);

/**
 * @brief The text of `<package>/resources.h(pp)`.
 *
 * The lookup, in order: `<ID>_RESOURCE_DIR`; `<program dir>/../share/<package>` (installed);
 * `<program dir>/share/<package>` (a `cx dist` archive); the program's directory in a build,
 * with `<package>/` below it for a dependency.
 *
 * @param package The package's name
 * @param language The package's language: C gets the C function only, C++ also a
 *        `std::filesystem::path` one
 * @param member Whether the package is a workspace member (or the root), whose resources sit
 *        next to the programs rather than in a directory of their own
 * @return The header's text
 */
std::string header(std::string_view package, Language language, bool member);

} // namespace cx::resources
