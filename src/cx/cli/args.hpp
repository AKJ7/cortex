/**
 * @file args.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The declarative argument parser behind every `cx` command, and `--help`.
 *
 * The same declarations drive the shell completion scripts: an option's or
 * argument's `choices` and `complete` say what can be typed there, and the
 * machine-readable reference of `cx help --format json|markdown`.
 */
#pragma once

#include "cx/formats/json.hpp"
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
    /**
     * More than `help` says, in the Markdown subset of `cli/markup`: shown by `--help` (not `-h`),
     * the man pages and the commands reference, after `help`.
     */
    std::string details = {};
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
    /**
     * The arguments after the positionals are names that may come between options
     * (`cx update fmt --precise 1.2.3`), not arguments passed through. Only `--` ends options.
     */
    bool trailing_names = false;
    /** The program the command belongs to, for usage lines and errors: `cx`, or `cx-registry`. */
    std::string program = "cx";
    /**
     * What the command does beyond `summary`, in the Markdown subset of `cli/markup`: shown by
     * `--help` (not `-h`), the man pages and the commands reference. Attached from `cli/command_docs`.
     */
    std::string description = {};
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
 * help is that subcommand's, with the options it shares with its parent. The full help
 * (`--help`, `cx help <command>`) adds the command's description and the options' details;
 * the short one (`-h`) has only the one-line texts.
 *
 * @param command The command
 * @param argv The arguments after the command's name, to find a subcommand in
 * @param full Whether to add the description and the options' details
 * @return The help text
 */
std::string help(const Command& command, std::span<const std::string> argv = {}, bool full = false);

/**
 * @brief The subcommand that `words` names, as `cx <command> <words> --help` would describe it.
 *
 * Like help(), it follows subcommands as deep as `words` names them; the result has its
 * parents' names (`cache gc`) and the options it shares with them.
 *
 * @param command The command
 * @param words Subcommand names after the command's name
 * @return The subcommand, or an error naming a word that is no subcommand
 */
Result<Command> subcommand_named(const Command& command, std::span<const std::string> words);

/**
 * @brief The usage line of a command without colors: `cx build [OPTIONS] [FILTER] [-- <ARGS>...]`.
 *
 * @param command The command
 * @return The line, without a newline
 */
std::string usage(const Command& command);

/**
 * @brief An option as JSON, as help_json() lists it.
 *
 * @param option The option
 * @return An object with `long`, `short`, `value`, `help`, `details`, `repeatable`, `optional_value` and
 *         `choices`
 */
json::Value option_json(const Option& option);

/**
 * @brief A command as JSON, for `cx help --format json`.
 *
 * The object has `name`, `summary`, `description` (Markdown, or empty), `usage`, `arguments`,
 * `options` and `subcommands` (`trailing_arguments` when it takes arguments after `--`).
 * Options carry `long`, `short` (or null), `value` (or null for a flag), `help`, `details`
 * (Markdown, or empty), `repeatable`, `optional_value` and `choices`.
 *
 * @param command The command
 * @return The JSON object
 */
json::Value help_json(const Command& command);

/**
 * @brief A command's reference in Markdown, for `cx help --format markdown`.
 *
 * A heading with the command (`## cx build`, so its anchor is `#cx-build`), its summary, usage,
 * description, and tables of its arguments, options (with their details) and subcommands,
 * followed by a section for each subcommand one level deeper.
 *
 * @param command The command
 * @param level The heading level of the command's section (`##` is 2)
 * @param shared Long names of options described once for every command (`quiet`, `help`): left out
 *               of the table, for a reference that lists them elsewhere
 * @return The Markdown text, ending with a newline
 */
std::string help_markdown(const Command& command, int level = 2, std::span<const std::string_view> shared = {});

} // namespace cx::args
