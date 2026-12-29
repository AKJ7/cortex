/**
 * @file manpages.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Man pages in roff (the `man(7)` macros), from the command table.
 */
#include "cx/cli/manpages.hpp"

#include "cx/cli/markup.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <vector>

namespace cx::manpages {

namespace {

using args::Command;
using args::Option;

/** The page name of a command: `cx-cache-gc` for `cx cache gc`. */
std::string page_name(std::string_view program, std::string_view name) {
    std::string out{program};
    if (!name.empty()) {
        out += "-" + std::string{name};
    }
    std::ranges::replace(out, ' ', '-');
    return out;
}

std::string page_name(const Command& command) { return page_name(command.program, command.name); }

/** A page reference, as SEE ALSO lists them: `\fBcx\-build\fR(1)`. */
std::string reference(std::string_view name) { return std::format("\\fB{}\\fR(1)", escape(name)); }

std::string upper(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

/** The book's URL, never hyphenated when a line breaks in it. */
std::string book_url() { return "\\%" + escape(kBookUrl); }

/** The `.TH` line: the page's title, section, (no) date, source and manual. */
std::string title(std::string_view name, std::string_view version) {
    // No date: the pages depend only on cx's version, so packaging them is reproducible.
    return std::format(".TH \"{}\" \"1\" \"\" \"cx {}\" \"cx Manual\"\n", escape(upper(name)), escape(version));
}

/** An option's term: `\fB\-p\fR, \fB\-\-package\fR \fI<NAME>\fR`. */
std::string option_term(const Option& o) {
    std::string out = o.short_name != 0 ? std::format("\\fB\\-{}\\fR, ", escape(std::string{o.short_name})) : "";
    out += std::format("\\fB\\-\\-{}\\fR", escape(o.long_name));
    if (!o.value_name.empty()) {
        const auto value = std::format("\\fI<{}>\\fR", escape(o.value_name));
        out += o.optional_value ? " [" + value + "]" : " " + value;
    }
    return out;
}

/**
 * The text after an option or argument: its help, its values and whether it repeats. Many help
 * texts already name their values or say "(repeatable)", as `--help` prints them; those aren't
 * repeated.
 */
std::string described(std::string_view help, const std::vector<std::string>& choices, bool repeatable) {
    std::string out = escape(help);
    const bool named = std::ranges::all_of(choices, [&](const std::string& c) { return help.contains(c); });
    if (!named) {
        std::string values;
        for (const auto& choice : choices) {
            values += std::format("{}\\fB{}\\fR", values.empty() ? "" : ", ", escape(choice));
        }
        out += std::format(" (one of {})", values);
    }
    if (repeatable && !help.contains("repeatable")) {
        out += " (repeatable)";
    }
    return out;
}

/** Inline Markdown as roff: links become their text, code spans bold (through escape()). */
std::string inline_roff(std::string_view text) { return escape(markup::plain(text)); }

/** A long text (`cli/markup`'s subset) as roff: paragraphs, bulleted items, literal code, subsections. */
std::string long_text(std::string_view text) {
    std::string out;
    for (const auto& block : markup::parse(text)) {
        switch (block.kind) {
        case markup::Block::Kind::Paragraph: out += ".PP\n" + inline_roff(block.text) + "\n"; break;
        case markup::Block::Kind::Item: out += ".IP \\(bu 2\n" + inline_roff(block.text) + "\n"; break;
        case markup::Block::Kind::Heading: out += ".SS " + escape(block.text) + "\n"; break;
        case markup::Block::Kind::Code: {
            // Code is printed as written: backticks are characters, not fonts.
            std::string code;
            bool line_start = true;
            for (const char c : block.text) {
                if (line_start && (c == '.' || c == '\'')) {
                    code += "\\&";
                }
                line_start = c == '\n';
                switch (c) {
                case '\\': code += "\\e"; break;
                case '-': code += "\\-"; break;
                case '`': code += "\\(ga"; break;
                default: code += c; break;
                }
            }
            out += ".PP\n.RS 4\n.nf\n" + code + "\n.fi\n.RE\n";
            break;
        }
        }
    }
    return out;
}

/** An option's details after its help, as the reference joins them. */
std::string details(const Option& o) { return o.details.empty() ? "" : ". " + inline_roff(o.details); }

/** One `.TP` entry: a term, then its indented description. */
std::string entry(std::string_view term, std::string_view text) { return std::format(".TP\n{}\n{}\n", term, text); }

std::string synopsis(const Command& command) {
    std::string out = std::format("\\fB{} {}\\fR [\\fIOPTIONS\\fR]", escape(command.program), escape(command.name));
    if (!command.subcommands.empty()) {
        out += " \\fI<COMMAND>\\fR";
    }
    for (const auto& p : command.positionals) {
        out += p.required ? std::format(" \\fI<{}>\\fR", escape(p.name)) : std::format(" [\\fI{}\\fR]", escape(p.name));
    }
    if (command.trailing_help) {
        out += " [\\-\\- \\fIARGS\\fR...]";
    }
    return out + "\n";
}

/** The subcommand `sub` of `command`, named and with options as its own help shows it. */
Command child(const Command& command, const Command& sub) {
    const std::vector<std::string> words{sub.name};
    auto found = args::subcommand_named(command, words);
    return found ? *found : sub;
}

/** The pages of `command` and of its subcommands, depth first. */
void collect(const Command& command, std::string_view version, std::vector<Page>& out) {
    out.push_back(page(command, version));
    for (const auto& sub : command.subcommands) {
        collect(child(command, sub), version, out);
    }
}

} // namespace

std::string escape(std::string_view text) {
    std::string out;
    bool at_line_start = true;
    bool in_code = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (at_line_start && (c == '.' || c == '\'')) {
            out += "\\&";
        }
        at_line_start = c == '\n';
        if (c == '`') {
            // Only a backtick with a partner opens a code span; a lone one is printed.
            if (in_code || text.find('`', i + 1) != std::string_view::npos) {
                out += in_code ? "\\fR" : "\\fB";
                in_code = !in_code;
                continue;
            }
            out += "\\(ga";
            continue;
        }
        switch (c) {
        case '\\': out += "\\e"; break;
        case '-': out += "\\-"; break;
        default: out += c; break;
        }
    }
    if (in_code) {
        out += "\\fR";
    }
    return out;
}

Page page(const Command& command, std::string_view version) {
    const auto name = page_name(command);
    std::string out = title(name, version);
    out += std::format(".SH NAME\n{} \\- {}\n", escape(name), escape(command.summary));
    out += ".SH SYNOPSIS\n" + synopsis(command);
    out += std::format(".SH DESCRIPTION\n{}\n{}", escape(command.summary), long_text(command.description));
    if (!command.subcommands.empty()) {
        out += ".SH COMMANDS\n";
        for (const auto& sub : command.subcommands) {
            out += entry(reference(page_name(child(command, sub))), escape(sub.summary));
        }
    }
    if (!command.positionals.empty() || command.trailing_help) {
        out += ".SH ARGUMENTS\n";
        for (const auto& p : command.positionals) {
            out += entry(std::format("\\fI{}\\fR", escape(p.required ? "<" + p.name + ">" : "[" + p.name + "]")),
                         described(p.help, p.choices, false));
        }
        if (command.trailing_help) {
            out += entry("\\fIARGS\\fR...", escape(*command.trailing_help));
        }
    }
    out += ".SH OPTIONS\n";
    for (const auto& o : command.options) {
        out += entry(option_term(o), described(o.help, o.choices, o.repeatable) + details(o));
    }
    out += entry("\\fB\\-h\\fR, \\fB\\-\\-help\\fR", "Print help.");
    // The parent command (`cx-cache` for `cx-cache-gc`), else cx(1), and the subcommands.
    std::vector<std::string> see_also;
    const auto last_space = command.name.rfind(' ');
    see_also.push_back(last_space == std::string::npos
                           ? command.program
                           : page_name(command.program, std::string_view{command.name}.substr(0, last_space)));
    for (const auto& sub : command.subcommands) {
        see_also.push_back(page_name(child(command, sub)));
    }
    std::string refs;
    for (const auto& ref : see_also) {
        refs += (refs.empty() ? "" : ",\n") + reference(ref);
    }
    out += std::format(".SH SEE ALSO\n{}\n.PP\nThe cx Book: {}\n", refs, book_url());
    return {.file = name + ".1", .text = std::move(out)};
}

std::vector<Page> pages(std::span<const Command> commands, const Command& globals, std::string_view version) {
    std::vector<Page> out;
    std::string text = title("cx", version);
    text += ".SH NAME\ncx \\- a package manager and build tool for C and C++\n";
    text += ".SH SYNOPSIS\n\\fBcx\\fR [\\fIOPTIONS\\fR] \\fI<COMMAND>\\fR [\\fIARGS\\fR...]\n";
    text += std::format(".SH DESCRIPTION\ncx builds C and C++ packages described by a \\fBcx.toml\\fR, resolves and "
                        "locks their dependencies, and runs their tests, in the style of Cargo and uv.\n.PP\nEach "
                        "command has its own page, listed below. The cx Book, {}, explains them in detail.\n",
                        book_url());
    text += ".SH COMMANDS\n";
    for (const auto& command : commands) {
        text += entry(reference(page_name(command)), escape(command.summary));
    }
    text += entry("\\fBcx help\\fR \\fI<COMMAND>\\fR", "Print help for a command.");
    text += ".SH OPTIONS\n";
    for (const auto& o : globals.options) {
        text += entry(option_term(o), described(o.help, o.choices, o.repeatable) + details(o));
    }
    text += ".SH ENVIRONMENT\nThe environment variables cx reads are listed in the book's configuration chapter. "
            "\\fBNO_COLOR\\fR turns colors off; \\fBCX_HOME\\fR moves cx's cache.\n";
    text += ".SH EXIT STATUS\n\\fB0\\fR success, \\fB1\\fR other errors, \\fB2\\fR usage, \\fB3\\fR manifest or "
            "configuration, \\fB4\\fR resolution, \\fB5\\fR network or registry, \\fB6\\fR build, \\fB7\\fR tests, "
            "\\fB8\\fR \\fB\\-\\-locked\\fR, \\fB9\\fR audit. \\fBcx run\\fR and external commands pass their "
            "program's own exit code through.\n";
    std::string refs;
    for (const auto& command : commands) {
        refs += (refs.empty() ? "" : ",\n") + reference(page_name(command));
    }
    text += std::format(".SH SEE ALSO\n{}\n.PP\nThe cx Book: {}\n", refs, book_url());
    out.push_back({.file = "cx.1", .text = std::move(text)});
    for (const auto& command : commands) {
        collect(command, version, out);
    }
    return out;
}

} // namespace cx::manpages
