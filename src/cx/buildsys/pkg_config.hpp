/**
 * @file pkg_config.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief pkg-config dependencies and the `.pc` files of installed libraries (roadmap 46).
 *
 * A `{ system = true, pkg-config = "<module>" }` dependency is found with CMake's
 * `pkg_check_modules(... IMPORTED_TARGET ...)` instead of `find_package`. Its `version`
 * uses cx's requirement syntax: the lower bound goes to pkg-config, and the generated
 * CMake checks the upper bound against the version found, because pkg-config can't put
 * two constraints on one module everywhere.
 */
#pragma once

#include "cx/support/error.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::pkg_config {

/** @brief A module and the versions a dependency accepts, as pkg-config and CMake see them. */
struct Check {
    /** The dependency's name in cx.toml. */
    std::string dependency;
    /** The pkg-config module, e.g. "gtk4". */
    std::string module;
    /** The module with its lower bound for `pkg_check_modules`: "gtk4>=4.10.0" or "zlib=1.3.1". */
    std::string spec;
    /** The exclusive upper bound, checked by the generated CMake: "5.0.0". */
    std::optional<std::string> below;
    /** The requirement as written, for messages ("" for any version). */
    std::string requirement;
};

/**
 * @brief Translates a dependency's `version` requirement for pkg-config.
 *
 * `^1.6` becomes `>=1.6.0` plus a check for `<2.0.0`; `=1.2.3` becomes `=1.2.3`;
 * no requirement accepts any version.
 *
 * @param dependency The dependency's name in cx.toml
 * @param module The pkg-config module
 * @param requirement The `version` requirement in cx's syntax, if any
 * @return The check, or an error for a requirement that isn't one range (`<1 || >2`)
 */
Result<Check> check(std::string_view dependency, std::string_view module,
                    const std::optional<std::string>& requirement);

/**
 * @brief The CMake variable prefix of a dependency's module: "CX_PC_<ID>".
 *
 * Its imported target is `PkgConfig::CX_PC_<ID>`.
 *
 * @param dependency The dependency's name in cx.toml
 * @return The prefix
 */
std::string prefix(std::string_view dependency);

/**
 * @brief The CMake that finds a module and checks its version.
 *
 * Expects `find_package(PkgConfig)` to have run.
 *
 * @param check The module and versions
 * @param indent Put in front of every line
 * @return The lines, each ending with a newline
 */
std::string find_module(const Check& check, std::string_view indent = "");

/** @brief What goes into the `.pc` file of an installed library. */
struct PcFile {
    std::string name;
    std::string description;
    std::string version;
    /** Modules users compile against, with their constraints: "gtk4 >= 4.10.0". */
    std::vector<std::string> requires_public;
    /** Modules only needed to link. */
    std::vector<std::string> requires_private;
    /** The library's own `-l` names. */
    std::vector<std::string> libs;
    /** `-l` names of bundled static libraries, for static linking. */
    std::vector<std::string> libs_private;
    /** Preprocessor definitions users need (`<ID>_STATIC_DEFINE`). */
    std::vector<std::string> defines;
};

/**
 * @brief The text of a `.pc` file whose paths are relative to its own directory.
 *
 * It refers to `@CX_PC_PREFIX@`, `@CMAKE_INSTALL_LIBDIR@` and `@CMAKE_INSTALL_INCLUDEDIR@`,
 * which the generated CMake fills in with `string(CONFIGURE ... @ONLY)`: `prefix` is
 * `${pcfiledir}/<relative path>`, so the installed tree can be moved.
 *
 * @param pc What the file describes
 * @return The template
 */
std::string pc_template(const PcFile& pc);

/**
 * @brief How a pkg-config constraint looks in `Requires`: "gtk4 >= 4.10.0".
 *
 * @param check The module and versions
 * @return The entry (the upper bound can't be expressed there and is left out)
 */
std::string requires_entry(const Check& check);

} // namespace cx::pkg_config
