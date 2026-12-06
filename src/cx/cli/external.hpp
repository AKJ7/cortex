/**
 * @file external.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief External subcommands (`cx-<name>` programs) and `[alias]` (roadmap 48).
 *
 * The command line looks a name up in this order: built-in commands, aliases, then a
 * `cx-<name>` program in PATH, `cx install`'s `bin` directory or `<CX_HOME>/bin`. The
 * current directory is never searched.
 */
#pragma once

#include "cx/config/config.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cx::cli::external {

/**
 * @brief The directories searched for `cx-<name>` programs.
 *
 * PATH's absolute directories, then `cx install`'s `<root>/bin`, then `<CX_HOME>/bin`,
 * each once.
 *
 * @return The directories, in search order
 */
std::vector<std::filesystem::path> search_dirs();

/**
 * @brief Finds the program of an external subcommand.
 *
 * @param name The subcommand, e.g. "hello" for `cx-hello`
 * @param dirs The directories to search (see search_dirs())
 * @return The program, or nullopt
 */
std::optional<std::filesystem::path> find(std::string_view name, const std::vector<std::filesystem::path>& dirs);

/**
 * @brief Every external subcommand in the directories.
 *
 * @param dirs The directories to search (see search_dirs())
 * @return Subcommand name -> program; for a name found twice, the first directory's
 */
std::map<std::string, std::filesystem::path> list(const std::vector<std::filesystem::path>& dirs);

/**
 * @brief Expands an alias from `[alias]`.
 *
 * An alias that names a built-in command is ignored (with a warning), and one whose
 * first word is another alias is an error, so expansion never loops.
 *
 * @param name The command name the user typed
 * @param config The configuration with the `[alias]` table
 * @param builtins The names of the built-in commands
 * @return The words the name stands for (the command first), nullopt when it isn't an
 *         alias, or an error for an alias of an alias
 */
Result<std::optional<std::vector<std::string>>> expand_alias(std::string_view name, const config::Config& config,
                                                             std::span<const std::string> builtins);

/**
 * @brief The closest known command to a mistyped one.
 *
 * @param name The name the user typed
 * @param candidates Built-in commands, aliases and external subcommands
 * @return The closest candidate within a small edit distance, or nullopt
 */
std::optional<std::string> suggest(std::string_view name, std::span<const std::string> candidates);

} // namespace cx::cli::external
