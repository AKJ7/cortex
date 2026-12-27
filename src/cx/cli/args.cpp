/**
 * @file args.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The argument parser, its subcommands, and the help text.
 */
#include "cx/cli/args.hpp"

#include "cx/cli/markup.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::args {

namespace {

/** The option of `options` that `arg` (`--name`, `--name=value`, `-x` or `-xVALUE`) names, if any. */
std::optional<std::size_t> find_option(const std::vector<Option>& options, std::string_view arg) {
    std::vector<Option>::const_iterator it;
    if (arg.starts_with("--")) {
        auto name = arg.substr(2);
        it = std::ranges::find(options, name.substr(0, name.find('=')), &Option::long_name);
    } else {
        it = std::ranges::find(options, arg.size() >= 2 ? arg[1] : '\0', &Option::short_name);
    }
    if (it == options.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(it - options.begin());
}

/** Whether the option word `arg` takes the next argument as its value (`--jobs 4`, not `--jobs=4`). */
bool takes_next(const Option& option, std::string_view arg, std::span<const std::string> argv, std::size_t i) {
    if (option.value_name.empty() || arg.contains('=') || (!arg.starts_with("--") && arg.size() > 2)) {
        return false;
    }
    // As parse() does: an optional value is only taken when the next word isn't an option.
    return !option.optional_value || (i + 1 < argv.size() && !argv[i + 1].starts_with('-'));
}

/**
 * The index in `argv` of the word that names a subcommand of `command`: the first one that is
 * neither an option nor an option's value. Options are looked up in `command` and then in its
 * subcommands, since a subcommand's option may come before the subcommand's name.
 */
std::optional<std::size_t> subcommand_position(const Command& command, std::span<const std::string> argv) {
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::string& arg = argv[i];
        if (arg == "--") {
            return std::nullopt;
        }
        if (!arg.starts_with('-') || arg == "-") {
            return i;
        }
        std::optional<Option> option;
        if (const auto own = find_option(command.options, arg)) {
            option = command.options[*own];
        } else {
            for (const auto& sub : command.subcommands) {
                if (const auto found = find_option(sub.options, arg)) {
                    option = sub.options[*found];
                    break;
                }
            }
        }
        if (option && takes_next(*option, arg, argv, i)) {
            ++i;
        }
    }
    return std::nullopt;
}

/** "`a`, `b` or `c`": the subcommands' names, for messages. */
std::string subcommand_list(const Command& command) {
    std::string out;
    for (std::size_t i = 0; i < command.subcommands.size(); ++i) {
        if (i > 0) {
            out += i + 1 == command.subcommands.size() ? " or " : ", ";
        }
        out += std::format("`{}`", command.subcommands[i].name);
    }
    return out;
}

/**
 * The command `cx <parent> <sub>` parses as: the subcommand, named `<parent> <sub>` (so usage
 * and errors show the whole command), with the parent's options after its own.
 */
Command with_parent(const Command& parent, const Command& sub) {
    Command out = sub;
    out.name = parent.name + " " + sub.name;
    for (const auto& option : parent.options) {
        if (!std::ranges::contains(out.options, option.long_name, &Option::long_name)) {
            out.options.push_back(option);
        }
    }
    return out;
}

/** The subcommand `argv` names, at its position in `argv`; nullopt when there is none or it's unknown. */
std::optional<std::pair<std::size_t, Command>> find_subcommand(const Command& command,
                                                               std::span<const std::string> argv) {
    const auto at = subcommand_position(command, argv);
    if (!at) {
        return std::nullopt;
    }
    const auto it = std::ranges::find(command.subcommands, argv[*at], &Command::name);
    if (it == command.subcommands.end()) {
        return std::nullopt;
    }
    return std::pair{*at, with_parent(command, *it)};
}

/** The arguments without the subcommand's name at `at`. */
std::vector<std::string> without(std::span<const std::string> argv, std::size_t at) {
    std::vector<std::string> out{argv.begin(), argv.begin() + static_cast<std::ptrdiff_t>(at)};
    out.insert(out.end(), argv.begin() + static_cast<std::ptrdiff_t>(at) + 1, argv.end());
    return out;
}

} // namespace

bool Matches::flag(std::string_view name) const {
    return values_.contains(name);
}

std::optional<std::string> Matches::value(std::string_view name) const {
    auto it = values_.find(name);
    if (it == values_.end() || it->second.empty()) {
        return std::nullopt;
    }
    return it->second.back();
}

std::vector<std::string> Matches::values(std::string_view name) const {
    auto it = values_.find(name);
    return it == values_.end() ? std::vector<std::string>{} : it->second;
}

std::optional<std::string> Matches::positional(std::size_t index) const {
    if (index < positionals_.size()) {
        return positionals_[index];
    }
    return std::nullopt;
}

std::optional<std::string> Matches::subcommand() const {
    if (subcommands_.empty()) {
        return std::nullopt;
    }
    return subcommands_.front();
}

Result<Matches> parse(const Command &command, std::span<const std::string> argv) {
    const auto full_name = command.program + " " + command.name;
    if (!command.subcommands.empty()) {
        const auto at = subcommand_position(command, argv);
        if (!at) {
            return fail("`{}` needs a subcommand: {}; see `{} --help`", full_name, subcommand_list(command), full_name);
        }
        const auto found = find_subcommand(command, argv);
        if (!found) {
            return fail("unknown subcommand `{}` for `{}` (expected {}); see `{} --help`", argv[*at], full_name,
                        subcommand_list(command), full_name);
        }
        const auto rest = without(argv, found->first);
        return parse(found->second, rest).transform([&](Matches m) {
            m.subcommands_.insert(m.subcommands_.begin(), argv[found->first]);
            return m;
        });
    }
    Matches m;
    const auto unexpected_argument = [&](const std::string &arg) {
        return fail("unexpected argument `{}` for `{}`; see `{} --help`", arg, full_name, full_name);
    };
    const auto store = [&](const Option &opt, std::string value) -> Result<void> {
        auto &slot = m.values_[opt.long_name];
        if (!opt.repeatable && !slot.empty() && !opt.value_name.empty()) {
            return fail("`--{}` was given more than once", opt.long_name);
        }
        slot.push_back(std::move(value));
        return {};
    };

    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::string &arg = argv[i];
        if (arg == "--") {
            if (!command.trailing_help) {
                return fail("`{}` does not accept arguments after `--`", full_name);
            }
            // After names given between options (trailing_names), not instead of them.
            m.trailing_.insert(m.trailing_.end(), argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
            break;
        }

        const Option *opt = nullptr;
        std::optional<std::string> inline_value;
        if (arg.starts_with("--")) {
            std::string name = arg.substr(2);
            if (auto eq = name.find('='); eq != std::string::npos) {
                inline_value = name.substr(eq + 1);
                name.resize(eq);
            }
            auto it = std::ranges::find(command.options, name, &Option::long_name);
            if (it == command.options.end()) {
                return unexpected_argument(arg);
            }
            opt = &*it;
        } else if (arg.size() >= 2 && arg[0] == '-' && arg[1] != '-') {
            auto it = std::ranges::find(command.options, arg[1], &Option::short_name);
            if (it == command.options.end()) {
                return unexpected_argument(arg);
            }
            opt = &*it;
            if (arg.size() > 2) {
                if (opt->value_name.empty()) {
                    return fail("flag `-{}` does not take a value", arg[1]);
                }
                inline_value = arg.substr(2);
            }
        } else {
            if (m.positionals_.size() >= command.positionals.size()) {
                if (command.trailing_help && command.trailing_names) {
                    m.trailing_.push_back(arg);
                    continue;
                }
                if (command.trailing_help) {
                    // `cx run foo bar` behaves like `cx run -- foo bar`.
                    m.trailing_.assign(argv.begin() + static_cast<std::ptrdiff_t>(i), argv.end());
                    break;
                }
                return fail("unexpected argument `{}` for `{}`", arg, full_name);
            }
            m.positionals_.push_back(arg);
            continue;
        }

        Result<void> stored;
        if (opt->value_name.empty()) {
            stored = inline_value ? fail("flag `--{}` does not take a value", opt->long_name) : store(*opt, "");
        } else if (inline_value) {
            stored = store(*opt, *inline_value);
        } else if (opt->optional_value && (i + 1 >= argv.size() || argv[i + 1].starts_with('-'))) {
            stored = store(*opt, "");
        } else if (i + 1 < argv.size()) {
            stored = store(*opt, argv[++i]);
        } else {
            stored = fail("`--{}` requires a value <{}>", opt->long_name, opt->value_name);
        }
        if (!stored) {
            return forward_error(stored);
        }
    }

    for (std::size_t i = 0; i < command.positionals.size(); ++i) {
        if (command.positionals[i].required && i >= m.positionals_.size()) {
            return fail("missing required argument <{}> for `{}`", command.positionals[i].name, full_name);
        }
    }
    return m;
}

Result<Command> subcommand_named(const Command& command, std::span<const std::string> words) {
    Command out = command;
    for (const auto& word : words) {
        const auto it = std::ranges::find(out.subcommands, word, &Command::name);
        if (it == out.subcommands.end()) {
            if (out.subcommands.empty()) {
                return fail_kind(ErrorKind::Usage, "`{} {}` has no subcommands", out.program, out.name);
            }
            return fail_kind(ErrorKind::Usage, "unknown subcommand `{}` for `{} {}` (expected {})", word, out.program,
                             out.name, subcommand_list(out));
        }
        out = with_parent(out, *it);
    }
    return out;
}

std::string usage(const Command& command) {
    std::string out = command.program + " " + command.name + " [OPTIONS]";
    if (!command.subcommands.empty()) {
        out += " <COMMAND>";
    }
    for (const auto& p : command.positionals) {
        out += p.required ? std::format(" <{}>", p.name) : std::format(" [{}]", p.name);
    }
    if (command.trailing_help) {
        out += " [-- <ARGS>...]";
    }
    return out;
}

json::Value option_json(const Option& o) {
    json::Value out = json::Object{};
    out.set("long", "--" + o.long_name);
    out.set("short", o.short_name != 0 ? json::Value{std::string{'-', o.short_name}} : json::Value{});
    out.set("value", o.value_name.empty() ? json::Value{} : json::Value{o.value_name});
    out.set("help", o.help);
    out.set("details", o.details);
    out.set("repeatable", o.repeatable);
    out.set("optional_value", o.optional_value);
    out.set("choices", json::strings(o.choices));
    return out;
}

json::Value help_json(const Command& command) {
    json::Array arguments;
    for (const auto& p : command.positionals) {
        json::Value arg = json::Object{};
        arg.set("name", p.name);
        arg.set("help", p.help);
        arg.set("required", p.required);
        arg.set("choices", json::strings(p.choices));
        arguments.push_back(std::move(arg));
    }
    json::Array options;
    for (const auto& o : command.options) {
        options.push_back(option_json(o));
    }
    json::Array subcommands;
    for (const auto& sub : command.subcommands) {
        subcommands.push_back(help_json(with_parent(command, sub)));
    }
    json::Value out = json::Object{};
    out.set("name", command.name);
    out.set("summary", command.summary);
    out.set("description", command.description);
    out.set("usage", usage(command));
    out.set("arguments", std::move(arguments));
    if (command.trailing_help) {
        out.set("trailing_arguments", *command.trailing_help);
    }
    out.set("options", std::move(options));
    out.set("subcommands", std::move(subcommands));
    return out;
}

std::string help_markdown(const Command& command, int level, std::span<const std::string_view> shared) {
    // A table cell: `|` would end it, and a line break would end the row.
    const auto cell = [](std::string_view text) {
        std::string out;
        for (const char c : markup::escape_html(text)) {
            if (c == '|') {
                out += "\\|";
            } else {
                out += c == '\n' ? ' ' : c;
            }
        }
        return out;
    };
    // Many help texts already name their values or say "(repeatable)", as `--help` prints them: those
    // aren't repeated (the man pages follow the same rule).
    const auto values = [](std::string_view help, const std::vector<std::string>& choices) {
        std::string out;
        if (std::ranges::all_of(choices, [&](const std::string& c) { return help.contains(c); })) {
            return out;
        }
        for (const auto& choice : choices) {
            out += std::format("{}`{}`", out.empty() ? " (one of " : ", ", choice);
        }
        return out.empty() ? out : out + ")";
    };
    std::string out =
        std::format("{} {} {}\n\n{}\n\n**Usage:** `{}`\n", std::string(static_cast<std::size_t>(level), '#'),
                    command.program, command.name, markup::escape_html(command.summary), usage(command));
    if (const auto description = markup::markdown(command.description, level); !description.empty()) {
        out += "\n" + description;
    }
    if (!command.positionals.empty() || command.trailing_help) {
        out += "\n**Arguments:**\n\n| Argument | Description |\n| --- | --- |\n";
        for (const auto& p : command.positionals) {
            out += std::format("| `{}` | {}{} |\n", p.required ? "<" + p.name + ">" : "[" + p.name + "]", cell(p.help),
                               cell(values(p.help, p.choices)));
        }
        if (command.trailing_help) {
            out += std::format("| `[ARGS]...` | {} |\n", cell(*command.trailing_help));
        }
    }
    std::string rows;
    for (const auto& o : command.options) {
        if (std::ranges::contains(shared, std::string_view{o.long_name})) {
            continue;
        }
        std::string spec =
            o.short_name != 0 ? std::format("-{}, --{}", o.short_name, o.long_name) : std::format("--{}", o.long_name);
        if (!o.value_name.empty()) {
            spec += o.optional_value ? " [<" + o.value_name + ">]" : " <" + o.value_name + ">";
        }
        const auto text = std::format("{}{}{}", o.help, values(o.help, o.choices),
                                      o.repeatable && !o.help.contains("repeatable") ? " (repeatable)" : "");
        rows += std::format("| `{}` | {} |\n", spec, cell(markup::joined(text, o.details)));
    }
    if (!std::ranges::contains(shared, std::string_view{"help"})) {
        rows += "| `-h, --help` | Print help |\n";
    }
    if (!rows.empty()) {
        out += "\n**Options:**\n\n| Option | Description |\n| --- | --- |\n" + rows;
    }
    if (!command.subcommands.empty()) {
        out += "\n**Commands:**\n\n| Command | Description |\n| --- | --- |\n";
        for (const auto& sub : command.subcommands) {
            out += std::format("| `{} {} {}` | {} |\n", command.program, command.name, sub.name, cell(sub.summary));
        }
        for (const auto& sub : command.subcommands) {
            out += "\n" + help_markdown(with_parent(command, sub), level + 1, shared);
        }
    }
    return out;
}

std::string help(const Command& command, std::span<const std::string> argv, bool full) {
    if (!command.subcommands.empty()) {
        if (const auto found = find_subcommand(command, argv)) {
            return help(found->second, without(argv, found->first), full);
        }
    }
    // Long texts wrap here; the one-line ones are written short enough not to need it.
    constexpr std::size_t kWidth = 100;
    using term::Style;
    constexpr auto kOut = term::Stream::Out;
    constexpr std::size_t kColumn = 26;
    const auto header = [](std::string_view text) { return term::paint(text, Style::Header, kOut); };
    const auto literal = [](std::string_view text) { return term::paint(text, Style::Literal, kOut); };
    const auto placeholder = [](std::string_view text) { return term::paint(text, Style::Placeholder, kOut); };
    // One "  <spec><padding><help>" row; `visible` is the spec's width without escape codes.
    const auto row = [&](const std::string &spec, std::size_t visible, std::string_view text) {
        const std::size_t pad = visible + 2 <= kColumn ? kColumn - visible : 2;
        return std::format("  {}{}{}\n", spec, std::string(pad, ' '), text);
    };

    std::string out = command.summary + "\n\n";
    if (full && !command.description.empty()) {
        out += markup::terminal(command.description, kWidth) + "\n";
    }
    out += header("Usage:") + " " + literal(command.program + " " + command.name) + " " + placeholder("[OPTIONS]");
    if (!command.subcommands.empty()) {
        out += " " + placeholder("<COMMAND>");
    }
    for (const auto &p : command.positionals) {
        out += " " + placeholder(p.required ? std::format("<{}>", p.name) : std::format("[{}]", p.name));
    }
    if (command.trailing_help) {
        out += " " + placeholder("[-- <ARGS>...]");
    }
    out += "\n";

    if (!command.subcommands.empty()) {
        out += "\n" + header("Commands:") + "\n";
        for (const auto &sub : command.subcommands) {
            out += row(literal(sub.name), sub.name.size(), sub.summary);
        }
    }

    if (!command.positionals.empty() || command.trailing_help) {
        out += "\n" + header("Arguments:") + "\n";
        for (const auto &p : command.positionals) {
            const auto spec = p.required ? "<" + p.name + ">" : "[" + p.name + "]";
            out += row(placeholder(spec), spec.size(), p.help);
        }
        if (command.trailing_help) {
            out += row(placeholder("[ARGS]..."), 9, *command.trailing_help);
        }
    }

    out += "\n" + header("Options:") + "\n";
    // Long-only options are indented so their names line up with "-x, --name".
    const auto option_row = [&](char short_name, std::string_view long_name, const std::string& value, bool optional,
                                std::string_view text, std::string_view details) {
        const std::string flags =
            short_name != 0 ? std::format("-{}, --{}", short_name, long_name) : std::format("--{}", long_name);
        std::string spec = (short_name != 0 ? "" : "    ") + literal(flags);
        std::size_t visible = flags.size() + (short_name != 0 ? 0 : 4);
        if (!value.empty()) {
            const auto shown = optional ? "[<" + value + ">]" : "<" + value + ">";
            spec += " " + placeholder(shown);
            visible += shown.size() + 1;
        }
        out += row(spec, visible, text);
        if (full && !details.empty()) {
            const std::string indent(kColumn + 2, ' ');
            out += markup::wrap(markup::plain(details), kWidth, indent, indent);
        }
    };
    for (const auto &o : command.options) {
        option_row(o.short_name, o.long_name, o.value_name, o.optional_value, o.help, o.details);
    }
    // `-h` and `--help` differ only when there is more to say.
    const bool more = !command.description.empty() ||
                      std::ranges::any_of(command.options, [](const Option& o) { return !o.details.empty(); });
    option_row('h', "help", "", false,
               !more ? "Print help" : (full ? "Print help (`-h`: a summary)" : "Print help (`--help`: more details)"),
               "");

    if (!command.subcommands.empty()) {
        out += std::format("\nSee `{}` for a command's arguments and options.\n",
                           literal(std::format("{} {} <COMMAND> --help", command.program, command.name)));
    }
    return out;
}

} // namespace cx::args
