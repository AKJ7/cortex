/**
 * @file completions.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Shell completion scripts (`cx completions <shell>`) and `cx __complete` (roadmap 49).
 *
 * The scripts are generated from the command table, so every command, option and fixed
 * value (`args::Option::choices`) is in them without extra work. Values that depend on
 * the project (binaries, features, members, dependencies...) come from the hidden
 * `cx __complete <kind> [<word>...]`, which only reads manifests and cx.lock: it never
 * resolves, never uses the network, and prints nothing when something fails.
 */
#pragma once

#include "cx/cli/args.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cx::completions {

/** @brief The shells cx writes completion scripts for. */
enum class Shell { Bash, Zsh, Fish, PowerShell };

/**
 * @brief Parses a shell name.
 *
 * @param name `bash`, `zsh`, `fish` or `powershell` (also `pwsh`)
 * @return The shell, or an error that lists the supported ones
 */
Result<Shell> parse_shell(std::string_view name);

/** @brief The names parse_shell() accepts, for completing `cx completions` itself. */
std::vector<std::string> shell_names();

/** @brief The options cx accepts before the command (`cx -v build`), as a command without a name. */
const args::Command& global_options();

/**
 * @brief Writes the completion script for a shell.
 *
 * The output depends only on `commands` (and the shell), so it is deterministic.
 *
 * @param shell The shell to write it for
 * @param commands The command table, in the order `cx --help` lists it
 * @return The script's text
 */
std::string script(Shell shell, std::span<const args::Command> commands);

/**
 * @brief The name `cx __complete` takes for a kind of value.
 *
 * @param kind A kind after `args::Complete::Dir`
 * @return Its name, e.g. "bin"; empty for kinds the shells complete themselves
 */
std::string_view kind_name(args::Complete kind);

/**
 * @brief Parses the kind given to `cx __complete`.
 *
 * @param name A name kind_name() returns
 * @return The kind, or nullopt for an unknown name
 */
std::optional<args::Complete> parse_kind(std::string_view name);

/**
 * @brief The project-dependent values for a kind, as `cx __complete` prints them.
 *
 * Like the commands that take these values, it works on the package around `cwd`: in a
 * workspace on every member at the root, on one member in its directory, and on the
 * member named by `-p`/`--package` in `words`. Problems (no project, a broken cx.toml)
 * give an empty list rather than an error.
 *
 * @param kind What to list (`Command` is not handled here: it needs the configuration)
 * @param words The command line after `cx`, for `-p`/`--package`
 * @param cwd The directory the shell is in
 * @return The values, sorted and without duplicates
 */
std::vector<std::string> candidates(args::Complete kind, std::span<const std::string> words,
                                    const std::filesystem::path& cwd);

} // namespace cx::completions
