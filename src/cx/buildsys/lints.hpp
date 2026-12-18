/**
 * @file lints.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `[lints]`: portable warning names, levels, and the flags each compiler gets for them.
 *
 * Each portable lint maps to a GCC flag, a Clang flag and MSVC warning numbers; a compiler
 * without an equivalent skips it. The `default` level is exactly the warning set cx used before
 * `[lints]` existed (`-Wall -Wextra -Wpedantic`, `/W4`), so no project's warnings change by
 * upgrading cx. Both build backends take their flags from here.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::lints {

/** @brief The compilers lints have flags for. */
enum class Compiler { Gcc, Clang, Msvc };

/**
 * @brief The names of the portable lints, sorted.
 *
 * @return Every name `[lints]` accepts besides its settings
 */
std::vector<std::string_view> known_names();

/**
 * @brief Whether `name` is a portable lint.
 *
 * @param name The key as written in `[lints]`
 * @return True for a name of known_names()
 */
bool is_known(std::string_view name);

/**
 * @brief Parses a `level` value.
 *
 * @param text "none", "default", "strict" or "pedantic"
 * @return The level, or an error listing the valid values
 */
Result<LintsSpec::Level> parse_level(std::string_view text);

/**
 * @brief Parses the value of one portable lint.
 *
 * @param name The lint, for the message
 * @param text "allow", "warn" or "deny"
 * @return The setting, or an error listing the valid values
 */
Result<LintsSpec::Setting> parse_setting(std::string_view name, std::string_view text);

/**
 * @brief The level's name as written in cx.toml.
 *
 * @param level The level
 * @return "none", "default", "strict" or "pedantic"
 */
std::string_view to_string(LintsSpec::Level level);

/**
 * @brief Whether a spec only asks for cx's default warnings, so the generated CMake keeps its
 *        compiler-independent form.
 *
 * `deny-warnings` doesn't count: it is applied separately.
 *
 * @param spec The lints
 * @return True for the default level with no lint set and no extra flags
 */
bool is_default_set(const LintsSpec& spec);

/**
 * @brief The warning flags a compiler gets for one language of a member's sources.
 *
 * In order: the level's flags, then each explicitly set lint by name (`-Wno-<x>`, `-W<x>`,
 * `-Werror=<x>`; MSVC `/wd`, `/w1`, `/we`), then the compiler's extra flags. C++-only lints
 * are left out of C sources. `deny-warnings` is not among them.
 *
 * @param spec The lints
 * @param compiler The compiler
 * @param cxx True for C++ sources, false for C
 * @return The flags
 */
std::vector<std::string> flags(const LintsSpec& spec, Compiler compiler, bool cxx);

/**
 * @brief The flag that turns every warning into an error.
 *
 * @param compiler The compiler
 * @return `-Werror` or `/WX`
 */
std::string_view deny_flag(Compiler compiler);

/**
 * @brief The lints as a `[lints]` table, for `cx package` to write out `workspace = true`.
 *
 * @param spec The lints
 * @return TOML text starting with `[lints]`, ending with a newline
 */
std::string to_toml(const LintsSpec& spec);

/**
 * @brief Whether the environment asks for warnings as errors (`CX_DENY_WARNINGS`).
 *
 * @return True when it is set to anything but "", "0", "false", "no" or "off"
 */
bool deny_from_env();

} // namespace cx::lints
