/**
 * @file args.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The declarative argument parser behind every `cx` command, and `--help`.
 *
 * The same declarations drive the shell completion scripts: an option's or
 * argument's `choices` and `complete` say what can be typed there.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cx::args {

/**
 * @brief What a shell completes for an option's value or an argument.
 *
 * The kinds after `Dir` depend on the project; the completion scripts ask
 * `cx __complete <kind>` for them.
 */
enum class Complete {
    /** Nothing to suggest (or only the fixed `choices`). */
    None,
    File,
    Dir,
    /** A binary of the package (or of the members in a workspace). */
    Bin,
    Example,
    Bench,
    /** A test program's stem. */
    Test,
    /** A fuzz target. */
    Fuzz,
    /** A workspace member (`-p`). */
    Member,
    /** A feature of the package: `[features]` and optional dependencies. */
    Feature,
    /** A profile: the built-in ones and the root's `[profile.*]`. */
    Profile,
    /** A dependency declared in the package's cx.toml. */
    Dependency,
    /** A package in cx.lock. */
    Locked,
    /** A cx command: built-in, alias or external `cx-<name>` program. */
    Command,
};

struct Option {
    std::string long_name;  // without leading "--"
    char short_name = 0;    // 0 = none
    std::string value_name; // empty = boolean flag
    std::string help;
    bool repeatable = false;
    /// The value may be left out (`cx run --example`), as in Cargo: the option is then
    /// present with an empty value, so the command can list what's available.
    bool optional_value = false;
    /** The values the option accepts, for completion (and nothing else: commands still check them). */
    std::vector<std::string> choices = {};
    /** What else a shell can complete for the value. */
    Complete complete = Complete::None;
};

struct Positional {
    std::string name;
    std::string help;
    bool required = false;
    /** The values the argument accepts, for completion. */
    std::vector<std::string> choices = {};
    /** What else a shell can complete for it. */
    Complete complete = Complete::None;
};

struct Command {
    std::string name;
    std::string summary;
    std::vector<Positional> positionals;
    std::vector<Option> options;
    /// Arguments after `--` are passed through (e.g. to the program for `cx run`).
    std::optional<std::string> trailing_help;
    /**
     * Subcommands (`cx cache gc`). The first argument that isn't an option names one, which
     * then parses the rest with its own positionals, options and `trailing_help`. This
     * command's own options are shared: they are accepted before and after the name.
     */
    std::vector<Command> subcommands = {};
    /** What a shell completes for the arguments after the positionals. */
    Complete trailing_complete = Complete::File;
    /** The program the command belongs to, for usage lines and errors: `cx`, or `cx-registry`. */
    std::string program = "cx";
};

class Matches {
  public:
    [[nodiscard]] bool flag(std::string_view name) const;
    [[nodiscard]] std::optional<std::string> value(std::string_view name) const;
    [[nodiscard]] std::vector<std::string> values(std::string_view name) const;
    /** The positional arguments, of the subcommand when there is one (its name isn't one of them). */
    [[nodiscard]] std::optional<std::string> positional(std::size_t index) const;
    [[nodiscard]] const std::vector<std::string> &trailing() const {
        return trailing_;
    }
    /** The name of the subcommand that was given (`gc` for `cx cache gc`), if the command has any. */
    [[nodiscard]] std::optional<std::string> subcommand() const;
    /** The subcommands' names, outermost first, for subcommands that have their own. */
    [[nodiscard]] const std::vector<std::string> &subcommand_path() const {
        return subcommands_;
    }

  private:
    friend Result<Matches> parse(const Command &, std::span<const std::string>);
    std::map<std::string, std::vector<std::string>, std::less<>> values_;
    std::vector<std::string> positionals_;
    std::vector<std::string> trailing_;
    std::vector<std::string> subcommands_;
};

/// Parses arguments (not including the command name).
Result<Matches> parse(const Command &command, std::span<const std::string> argv);

/**
 * @brief Renders `cx <command> --help`, or a subcommand's help.
 *
 * A command with subcommands lists them; when `argv` names one (`cx cache gc --help`), the
 * help is that subcommand's, with the options it shares with its parent.
 *
 * @param command The command
 * @param argv The arguments after the command's name, to find a subcommand in
 * @return The help text
 */
std::string help(const Command &command, std::span<const std::string> argv = {});

} // namespace cx::args
