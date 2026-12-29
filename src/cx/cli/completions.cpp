/**
 * @file completions.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The bash, zsh, fish and PowerShell completion scripts, and the values of `cx __complete`.
 *
 * Every script works the same way. It finds the command (the first word after `cx` that
 * isn't a global option), follows subcommands (`cx cache gc`) while the next argument
 * names one, and then decides whether the word being completed is an option, an
 * option's value or the n-th argument, by skipping the values of the options that take
 * one. A subcommand's path (`cache gc`) is its key in the script's tables, and its
 * options include its parents', which the parser accepts there too. Fixed values are
 * written into the script; project values come from `cx __complete <kind>`.
 */
#include "cx/cli/completions.hpp"

#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/workspace.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <set>
#include <utility>

namespace cx::completions {
namespace {

using args::Command;
using args::Complete;
using args::Option;
using args::Positional;

/** @brief What can be typed in one place: an option's value or an argument. */
struct Slot {
    std::vector<std::string> choices;
    Complete complete = Complete::None;
};

Slot slot_of(const Option& o) { return {.choices = o.choices, .complete = o.complete}; }
Slot slot_of(const Positional& p) { return {.choices = p.choices, .complete = p.complete}; }

/** @brief `-h`/`--help`, which every command accepts but no table lists. */
const Option kHelp{"help", 'h', "", "Print help"};

/** @brief A command or subcommand, as the scripts see it. */
struct Flat {
    /** `build`, or a subcommand's path such as `cache gc`. */
    std::string key;
    std::string summary;
    /** Its own options, its parents' and `--help`. */
    std::vector<Option> options;
    std::vector<Positional> positionals;
    /** Whether arguments after the positionals are accepted (`trailing_help`). */
    bool trailing = false;
    Complete trailing_complete = Complete::File;
    /** Its subcommands' names and summaries; their keys are `<key> <name>`. */
    std::vector<std::pair<std::string, std::string>> subcommands;
};

void flatten(const Command& c, const std::string& key, std::vector<Option> inherited, std::vector<Flat>& out) {
    inherited.insert(inherited.end(), c.options.begin(), c.options.end());
    Flat flat{.key = key,
              .summary = c.summary,
              .options = inherited,
              .positionals = c.positionals,
              .trailing = c.trailing_help.has_value(),
              .trailing_complete = c.trailing_complete,
              .subcommands = {}};
    flat.options.push_back(kHelp);
    for (const auto& sub : c.subcommands) {
        flat.subcommands.emplace_back(sub.name, sub.summary);
    }
    out.push_back(std::move(flat));
    for (const auto& sub : c.subcommands) {
        flatten(sub, key + " " + sub.name, inherited, out);
    }
}

/** @brief `help`'s own entry: one argument, a command. */
const Command& help_command() {
    static const Command help{
        "help", "Print help for a command", {{"COMMAND", "The command", false, {}, Complete::Command}}, {}, {}};
    return help;
}

/** @brief The table plus `help`, with every subcommand, parents first. */
std::vector<Flat> flat_table(std::span<const Command> commands) {
    std::vector<Flat> out;
    for (const auto& c : commands) {
        flatten(c, c.name, {}, out);
    }
    flatten(help_command(), "help", {}, out);
    return out;
}

/** @brief The commands `cx` itself offers (not subcommands), with `help`. */
std::vector<const Flat*> top_level(const std::vector<Flat>& table) {
    std::vector<const Flat*> out;
    for (const auto& f : table) {
        if (f.key.find(' ') == std::string::npos) {
            out.push_back(&f);
        }
    }
    return out;
}

/** @brief The spellings of an option: `--name` and, if it has one, `-x`. */
std::vector<std::string> spellings(const Option& o) {
    std::vector<std::string> out{"--" + o.long_name};
    if (o.short_name != 0) {
        out.push_back(std::string{'-', o.short_name});
    }
    return out;
}

bool takes_value(const Option& o) { return !o.value_name.empty(); }

bool is_dynamic(Complete kind) { return kind != Complete::None && kind != Complete::File && kind != Complete::Dir; }

std::string join(const std::vector<std::string>& items, std::string_view separator = " ") {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : std::string{separator}) + item;
    }
    return out;
}

std::vector<std::string> names_of(const std::vector<std::pair<std::string, std::string>>& items) {
    std::vector<std::string> out;
    for (const auto& [name, _] : items) {
        out.push_back(name);
    }
    return out;
}

/** @brief Every option spelling of a command, and those that take a value. */
std::vector<std::string> option_words(const Flat& f, bool valued_only) {
    std::vector<std::string> out;
    for (const auto& o : f.options) {
        if (!valued_only || takes_value(o)) {
            const auto s = spellings(o);
            out.insert(out.end(), s.begin(), s.end());
        }
    }
    return out;
}

/** @brief A name made of a key's letters, for shell functions and variables (`cache gc` -> `cache__gc`). */
std::string identifier(std::string_view key) {
    std::string out;
    for (const char c : key) {
        out += c == ' ' ? std::string{"__"} : c == '-' ? std::string{"_"} : std::string{c};
    }
    return out;
}

/** @brief The script's first comment line: which shell, and the command and cx that wrote it. */
std::string header_line(std::string_view shell, std::string_view argument) {
    return std::format("# {} completion for cx, written by `cx completions {}` (cx {}).\n", shell, argument, kVersion);
}

// --- bash --------------------------------------------------------------------------

/** @brief The bash statement that completes a slot (`cur` is the word so far). */
std::string bash_action(const Slot& slot, const std::vector<std::string>& extra = {}) {
    std::vector<std::string> words = slot.choices;
    words.insert(words.end(), extra.begin(), extra.end());
    switch (slot.complete) {
    case Complete::File: return "_cx_files";
    case Complete::Dir: return "_cx_dirs";
    case Complete::None: return words.empty() ? ":" : std::format("_cx_reply \"{}\"", join(words));
    default: break;
    }
    return words.empty() ? std::format("_cx_dynamic {}", kind_name(slot.complete))
                         : std::format("_cx_dynamic {} \"{}\"", kind_name(slot.complete), join(words));
}

std::string bash_script(std::span<const Command> commands) {
    const auto table = flat_table(commands);
    std::vector<std::string> names;
    for (const auto* f : top_level(table)) {
        names.push_back(f->key);
    }
    std::string out = header_line("Bash", "bash");
    out += R"sh(# Install it with:
#   cx completions bash > ~/.local/share/bash-completion/completions/cx
# or add `eval "$(cx completions bash)"` to ~/.bashrc.

_cx_reply() {
    local IFS=$' \t\n'
    COMPREPLY=($(compgen -W "$1" -- "$cur"))
}

# _cx_dynamic <kind> [<more words>]: values from `cx __complete`, which reads the project.
_cx_dynamic() {
    local IFS=$'\n' found
    found="$(command cx __complete "$1" "${COMP_WORDS[@]:1:COMP_CWORD-1}" 2>/dev/null)"
    found="${found//$'\r'/}" # Git Bash on Windows
    local extra="${2:-}"
    COMPREPLY=($(compgen -W "$found"$'\n'"${extra// /$'\n'}" -- "$cur"))
}

_cx_files() {
    compopt -o filenames 2>/dev/null
    local IFS=$'\n'
    COMPREPLY=($(compgen -f -- "$cur"))
}

_cx_dirs() {
    compopt -o filenames 2>/dev/null
    local IFS=$'\n'
    COMPREPLY=($(compgen -d -- "$cur"))
}

# The options of a command (or of a subcommand's path, such as "cache gc").
_cx_options() {
    case "$1" in
)sh";
    for (const auto& f : table) {
        out += std::format("        \"{}\") echo \"{}\" ;;\n", f.key, join(option_words(f, false)));
    }
    out += R"sh(    esac
}

# The options of a command that take a value.
_cx_valued() {
    case "$1" in
)sh";
    for (const auto& f : table) {
        if (const auto valued = option_words(f, true); !valued.empty()) {
            out += std::format("        \"{}\") echo \"{}\" ;;\n", f.key, join(valued));
        }
    }
    out += R"sh(    esac
}

# The subcommands of a command.
_cx_subcommands() {
    case "$1" in
)sh";
    for (const auto& f : table) {
        if (!f.subcommands.empty()) {
            out += std::format("        \"{}\") echo \"{}\" ;;\n", f.key, join(names_of(f.subcommands)));
        }
    }
    out += R"sh(    esac
}

# _cx_value <command> <option>: completes the option's value.
_cx_value() {
    case "$1 $2" in
)sh";
    for (const auto& f : table) {
        for (const auto& o : f.options) {
            if (!takes_value(o)) {
                continue;
            }
            std::vector<std::string> patterns;
            for (const auto& s : spellings(o)) {
                patterns.push_back(std::format("\"{} {}\"", f.key, s));
            }
            out += std::format("        {}) {} ;;\n", join(patterns, "|"), bash_action(slot_of(o)));
        }
    }
    out += R"sh(    esac
}

# _cx_positional <command> <n>: completes the command's n-th argument (from 0).
_cx_positional() {
    case "$1 $2" in
)sh";
    for (const auto& f : table) {
        if (!f.subcommands.empty()) {
            out += std::format("        \"{} 0\") _cx_reply \"{}\" ;;\n", f.key, join(names_of(f.subcommands)));
        }
        for (std::size_t i = 0; i < f.positionals.size(); ++i) {
            const auto& p = f.positionals[i];
            const auto extra = p.complete == Complete::Command ? names : std::vector<std::string>{};
            out += std::format("        \"{} {}\") {} ;;\n", f.key, i, bash_action(slot_of(p), extra));
        }
        // Past the arguments: what the command passes on, else nothing.
        const auto extra = f.trailing_complete == Complete::Command ? names : std::vector<std::string>{};
        out += std::format("        \"{} \"*) {} ;;\n", f.key,
                           f.trailing ? bash_action({.choices = {}, .complete = f.trailing_complete}, extra) : ":");
    }
    // An external `cx-<name>` command: its arguments aren't known.
    out += R"sh(        *) _cx_files ;;
    esac
}

_cx() {
    local cur="${COMP_WORDS[COMP_CWORD]}" prev="" opt="" cmd="" w i n=0
    COMPREPLY=()
    (( COMP_CWORD > 0 )) && prev="${COMP_WORDS[COMP_CWORD-1]}"
    # `--name=value`: bash splits the word at `=`.
    if [[ "$cur" == "=" ]]; then
        opt="$prev"
        cur=""
    elif [[ "$prev" == "=" ]] && (( COMP_CWORD >= 2 )); then
        opt="${COMP_WORDS[COMP_CWORD-2]}"
    fi
    # The command: the first word that isn't a global option (or --color's value).
    for (( i = 1; i < COMP_CWORD; i++ )); do
        w="${COMP_WORDS[i]}"
        case "$w" in
            --color) if [[ "${COMP_WORDS[i+1]-}" == "=" ]]; then i=$((i + 2)); else i=$((i + 1)); fi ;;
            -* | =) ;;
            *) cmd="$w"; break ;;
        esac
    done
    if [[ -z "$cmd" ]]; then
        if [[ "$opt" == --color || ( -z "$opt" && "$prev" == --color ) ]]; then
            _cx_reply "auto always never"
        elif [[ "$cur" == -* ]]; then
)sh";
    {
        std::vector<std::string> globals;
        for (const auto& o : global_options().options) {
            const auto s = spellings(o);
            globals.insert(globals.end(), s.begin(), s.end());
        }
        out += std::format("            _cx_reply \"{}\"\n", join(globals));
    }
    out += std::format(R"sh(        else
            _cx_dynamic command "{}"
        fi
        return 0
    fi
)sh",
                       join(names));
    out += R"sh(    local valued=" $(_cx_valued "$cmd") " subcommands=" $(_cx_subcommands "$cmd") "
    if [[ -z "$opt" ]]; then
        for (( i++; i < COMP_CWORD; i++ )); do
            w="${COMP_WORDS[i]}"
            if [[ "$w" == "--" ]]; then
                _cx_positional "$cmd" 999999
                return 0
            fi
            if [[ "$w" == "=" ]]; then
                i=$((i + 1))
                continue
            fi
            if [[ "$w" == -* ]]; then
                if [[ "$valued" == *" $w "* && "${COMP_WORDS[i+1]-}" != "=" ]]; then
                    if (( i + 1 == COMP_CWORD )); then
                        opt="$w"
                        break
                    fi
                    i=$((i + 1))
                fi
                continue
            fi
            # A subcommand: from here on, its options and arguments.
            if (( n == 0 )) && [[ "$subcommands" == *" $w "* ]]; then
                cmd="$cmd $w"
                valued=" $(_cx_valued "$cmd") "
                subcommands=" $(_cx_subcommands "$cmd") "
                continue
            fi
            n=$((n + 1))
        done
    fi
    if [[ -n "$opt" ]]; then
        _cx_value "$cmd" "$opt"
    elif [[ "$cur" == -* ]]; then
        _cx_reply "$(_cx_options "$cmd")"
    else
        _cx_positional "$cmd" "$n"
    fi
    return 0
}

complete -F _cx cx
)sh";
    return out;
}

// --- zsh ---------------------------------------------------------------------------

/** @brief Text inside a single-quoted zsh word. */
std::string zsh_quote(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += c == '\'' ? std::string{"'\\''"} : std::string{c};
    }
    return out;
}

/** @brief An option's help inside `[...]` of an `_arguments` spec. */
std::string zsh_help(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == '[' || c == ']' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return zsh_quote(out);
}

/** @brief A message part (between `:`) of an `_arguments` spec, or a `name:description` entry. */
std::string zsh_part(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == ':' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return zsh_quote(out);
}

std::string zsh_action(const Slot& slot) {
    switch (slot.complete) {
    case Complete::File: return "_files";
    case Complete::Dir: return "_files -/";
    case Complete::Command: return "_cx_commands";
    case Complete::None: return slot.choices.empty() ? " " : "(" + join(slot.choices) + ")";
    default: break;
    }
    return std::format("_cx_dynamic {}", kind_name(slot.complete));
}

/** @brief One option as `_arguments` specs (one word, or a brace pair for `-x`/`--name`). */
std::string zsh_option(const Option& o) {
    const std::string value =
        takes_value(o) ? std::format(":{}:{}", zsh_part(o.value_name), zsh_quote(zsh_action(slot_of(o)))) : "";
    const std::string help = std::format("[{}]{}", zsh_help(o.help), value);
    const std::string long_spec = "--" + o.long_name + (takes_value(o) ? "=" : "");
    if (o.short_name == 0) {
        return std::format("'{}{}{}'", o.repeatable ? "*" : "", long_spec, help);
    }
    const std::string short_spec = std::string{'-', o.short_name} + (takes_value(o) ? "+" : "");
    const std::string prefix =
        o.repeatable ? "'*'" : std::format("'(-{} --{})'", std::string{o.short_name}, o.long_name);
    return std::format("{}{{{},{}}}'{}'", prefix, short_spec, long_spec, help);
}

/** @brief The function that completes a command's words (`words[1]` is its name). */
void zsh_function(std::string& out, const Flat& f) {
    const auto id = identifier(f.key);
    if (!f.subcommands.empty()) {
        out += std::format("_cx_subcommands_{}() {{\n    local -a subcommands\n    subcommands=(\n", id);
        for (const auto& [name, summary] : f.subcommands) {
            out += std::format("        '{}:{}'\n", zsh_part(name), zsh_quote(summary));
        }
        out += "    )\n    _describe -t commands 'subcommand' subcommands\n}\n\n";
    }
    out += std::format("_cx_command_{}() {{\n", id);
    out += "    local curcontext=\"$curcontext\" state line ret=1\n    typeset -A opt_args\n";
    out += std::format("    _arguments -C -S \\\n");
    for (const auto& o : f.options) {
        out += std::format("        {} \\\n", zsh_option(o));
    }
    if (!f.subcommands.empty()) {
        out += std::format("        '1: :_cx_subcommands_{}' \\\n        '*:: :->subcommand' \\\n", id);
    } else {
        for (std::size_t i = 0; i < f.positionals.size(); ++i) {
            const auto& p = f.positionals[i];
            out += std::format("        '{}:{}{}:{}' \\\n", i + 1, p.required ? "" : ":", zsh_part(p.name),
                               zsh_quote(zsh_action(slot_of(p))));
        }
        if (f.trailing) {
            out += std::format("        '*:{}:{}' \\\n", zsh_part("ARGS"),
                               zsh_quote(zsh_action({.choices = {}, .complete = f.trailing_complete})));
        }
    }
    out += "        && ret=0\n";
    if (!f.subcommands.empty()) {
        out += "    case $state in\n        subcommand)\n";
        out += std::format("            curcontext=\"${{curcontext%:*:*}}:cx-{}-${{words[1]}}:\"\n", id);
        out += "            case ${words[1]} in\n";
        for (const auto& [name, _] : f.subcommands) {
            out += std::format("                {}) _cx_command_{} && ret=0 ;;\n", name,
                               identifier(f.key + " " + name));
        }
        out += "            esac\n            ;;\n    esac\n";
    }
    out += "    return ret\n}\n\n";
}

std::string zsh_script(std::span<const Command> commands) {
    const auto table = flat_table(commands);
    std::string out = "#compdef cx\n" + header_line("Zsh", "zsh");
    out += R"sh(# Install it as `_cx` in a directory of $fpath, e.g.:
#   cx completions zsh > ~/.zfunc/_cx    # with `fpath+=(~/.zfunc)` before `compinit` in ~/.zshrc
# or add `source <(cx completions zsh)` to ~/.zshrc, after `compinit`.

# _cx_dynamic <kind>: values from `cx __complete`, which reads the project.
_cx_dynamic() {
    local -a items
    items=("${(@f)$(command cx __complete "$1" "${(@)words[1,CURRENT-1]}" 2>/dev/null)}")
    items=(${items:#})
    compadd -a items
}

_cx_commands() {
    local -a commands extra
    commands=(
)sh";
    for (const auto* f : top_level(table)) {
        out += std::format("        '{}:{}'\n", zsh_part(f->key), zsh_quote(f->summary));
    }
    out += R"sh(    )
    _describe -t commands 'cx command' commands
    extra=("${(@f)$(command cx __complete command 2>/dev/null)}")
    extra=(${extra:#})
    (( ${#extra} )) && compadd -a extra
    return 0
}

)sh";
    for (const auto& f : table) {
        zsh_function(out, f);
    }
    out += R"sh(_cx() {
    local curcontext="$curcontext" state line ret=1
    typeset -A opt_args
    _arguments -C \
)sh";
    for (const auto& o : global_options().options) {
        out += std::format("        {} \\\n", zsh_option(o));
    }
    out += R"sh(        '1: :_cx_commands' \
        '*:: :->command' \
        && ret=0
    case $state in
        command)
            curcontext="${curcontext%:*:*}:cx-${words[1]}:"
            case ${words[1]} in
)sh";
    for (const auto* f : top_level(table)) {
        out += std::format("                {}) _cx_command_{} && ret=0 ;;\n", f->key, identifier(f->key));
    }
    out += R"sh(                *) _files && ret=0 ;;
            esac
            ;;
    esac
    return ret
}

if [[ "${zsh_eval_context[-1]}" == loadautofunc ]]; then
    _cx "$@"
else
    compdef _cx cx
fi
)sh";
    return out;
}

// --- fish --------------------------------------------------------------------------

/** @brief A single-quoted fish string. */
std::string fish_quote(std::string_view text) {
    std::string out = "'";
    for (const char c : text) {
        if (c == '\\' || c == '\'') {
            out += '\\';
        }
        out += c;
    }
    return out + "'";
}

/** @brief The `complete` flags for an option's value. */
std::string fish_value(const Slot& slot) {
    switch (slot.complete) {
    case Complete::File: return "-r -F";
    case Complete::Dir: return "-x -a '(__fish_complete_directories (commandline -ct))'";
    case Complete::None: return slot.choices.empty() ? "-x" : "-x -a " + fish_quote(join(slot.choices));
    default: break;
    }
    return std::format("-x -a '(__cx_dynamic {})'", kind_name(slot.complete));
}

/** @brief The `complete` lines for an argument (`condition` says when it's the one being completed). */
std::string fish_argument(const Slot& slot, const std::string& condition, const std::vector<const Flat*>& top) {
    if (slot.complete == Complete::Command) {
        std::string out;
        for (const auto* f : top) {
            out += std::format("complete -c cx -n {} -a {} -d {}\n", condition, f->key, fish_quote(f->summary));
        }
        return out + std::format("complete -c cx -n {} -a '(__cx_dynamic command)'\n", condition);
    }
    if (slot.complete == Complete::File) {
        return std::format("complete -c cx -n {} -F\n", condition);
    }
    if (slot.complete == Complete::None && slot.choices.empty()) {
        return {};
    }
    // `-x -a ...` without the `-x`, which only means something for options.
    return std::format("complete -c cx -n {} {}\n", condition, fish_value(slot).substr(3));
}

std::string fish_script(std::span<const Command> commands) {
    const auto table = flat_table(commands);
    const auto top = top_level(table);
    std::string out = header_line("Fish", "fish");
    out += R"sh(# Install it with:
#   cx completions fish > ~/.config/fish/completions/cx.fish

# Where the command line is: the command's path ("build", "cache gc") on the first line,
# then how many of its arguments come before the word being completed, then 1 after `--`.
function __cx_state
    set -l words (commandline -opc)
    set -e words[1]
    set -l key
    set -l n 0
    set -l skip 0
    for w in $words
        if test $skip -eq 1
            set skip 0
            continue
        end
        if test -z "$key"
            switch $w
                case --color
                    set skip 1
                case '-*'
                case '*'
                    set key $w
            end
            continue
        end
        if test "$w" = --
            printf '%s\n' $key $n 1
            return 0
        end
        set -l id (string replace -a -- ' ' __ $key | string replace -a -- - _)
        set -l valued __cx_valued_$id
        set -l subcommands __cx_subcommands_$id
        if string match -q -- '-*' $w
            if contains -- $w $$valued
                set skip 1
            end
            continue
        end
        if test $n -eq 0; and contains -- $w $$subcommands
            set key "$key $w"
            continue
        end
        set n (math $n + 1)
    end
    test -n "$key"; or return 1
    printf '%s\n' $key $n 0
end

function __cx_needs_command
    not __cx_state >/dev/null
end

# __cx_using <path>: whether the command line is in that command.
function __cx_using
    set -l state (__cx_state)
    and test "$state[1]" = "$argv[1]"
end

# __cx_position <path> <n> [more]: whether the word being completed is that command's
# n-th argument (from 0); with `more`, the n-th or a later one, or one after `--`.
function __cx_position
    set -l state (__cx_state)
    or return 1
    test "$state[1]" = "$argv[1]"; or return 1
    if test (count $argv) -ge 3
        test $state[2] -ge $argv[2]; or test $state[3] -eq 1
    else
        test $state[2] -eq $argv[2]; and test $state[3] -eq 0
    end
end

# __cx_dynamic <kind>: values from `cx __complete`, which reads the project.
function __cx_dynamic
    set -l words (commandline -opc)
    set -e words[1]
    command cx __complete $argv[1] $words 2>/dev/null
end

complete -c cx -f
)sh";
    for (const auto& f : table) {
        if (const auto valued = option_words(f, true); !valued.empty()) {
            out += std::format("set -g -- __cx_valued_{} {}\n", identifier(f.key), join(valued));
        }
        if (!f.subcommands.empty()) {
            out += std::format("set -g -- __cx_subcommands_{} {}\n", identifier(f.key), join(names_of(f.subcommands)));
        }
    }
    const auto option_line = [](const Option& o, const std::string& condition) {
        std::string line = std::format("complete -c cx -n {}", condition);
        if (o.short_name != 0) {
            line += std::format(" -s {}", o.short_name);
        }
        line += std::format(" -l {}", o.long_name);
        if (takes_value(o)) {
            line += " " + fish_value(slot_of(o));
        }
        return line + std::format(" -d {}\n", fish_quote(o.help));
    };
    out += "\n# Global options and commands.\n";
    for (const auto& o : global_options().options) {
        out += option_line(o, "__cx_needs_command");
    }
    for (const auto* f : top) {
        out += std::format("complete -c cx -n __cx_needs_command -a {} -d {}\n", f->key, fish_quote(f->summary));
    }
    out += "complete -c cx -n __cx_needs_command -a '(__cx_dynamic command)'\n";
    for (const auto& f : table) {
        out += std::format("\n# cx {}\n", f.key);
        const auto using_it = fish_quote(std::format("__cx_using '{}'", f.key));
        for (const auto& o : f.options) {
            out += option_line(o, using_it);
        }
        const auto position = [&](std::size_t n, bool more) {
            return fish_quote(std::format("__cx_position '{}' {}{}", f.key, n, more ? " more" : ""));
        };
        for (const auto& [name, summary] : f.subcommands) {
            out += std::format("complete -c cx -n {} -a {} -d {}\n", position(0, false), name, fish_quote(summary));
        }
        for (std::size_t i = 0; i < f.positionals.size(); ++i) {
            out += fish_argument(slot_of(f.positionals[i]), position(i, false), top);
        }
        if (f.trailing) {
            out += fish_argument({.choices = {}, .complete = f.trailing_complete}, position(f.positionals.size(), true),
                                 top);
        }
    }
    return out;
}

// --- PowerShell --------------------------------------------------------------------

/** @brief A single-quoted PowerShell string. */
std::string ps_quote(std::string_view text) {
    std::string out = "'";
    for (const char c : text) {
        out += c == '\'' ? std::string{"''"} : std::string{c};
    }
    return out + "'";
}

/** @brief A slot as the script's spec string: `v:`, `c:<words>`, `f:`, `d:` or `x:<kind>`. */
std::string ps_spec(const Slot& slot) {
    switch (slot.complete) {
    case Complete::File: return "f:";
    case Complete::Dir: return "d:";
    case Complete::None: return slot.choices.empty() ? "v:" : "c:" + join(slot.choices);
    default: break;
    }
    return std::format("x:{}", kind_name(slot.complete));
}

/** @brief `@(@(<spelling>, <help>, <spec>), ...)` rows for options. */
std::string ps_options(const std::vector<Option>& options, std::string_view indent) {
    std::vector<std::string> rows;
    for (const auto& o : options) {
        for (const auto& s : spellings(o)) {
            rows.push_back(std::format("{}@({}, {}, {})", indent, ps_quote(s), ps_quote(o.help),
                                       ps_quote(takes_value(o) ? ps_spec(slot_of(o)) : "")));
        }
    }
    return join(rows, ",\n") + "\n";
}

void ps_command(std::string& out, const Flat& f) {
    out += std::format("        {} = @{{\n", ps_quote(f.key));
    out += std::format("            Summary = {}\n", ps_quote(f.summary));
    // Arrays, not hashtables: PowerShell's keys ignore case, and `-v` isn't `-V`. Every
    // command has `-h` and `--help`, so the outer array never collapses to one element.
    out += "            Options = @(\n" + ps_options(f.options, "                ") + "            )\n";
    std::vector<std::string> positionals;
    for (const auto& p : f.positionals) {
        positionals.push_back(ps_quote(ps_spec(slot_of(p))));
    }
    out += std::format("            Positionals = @({})\n", join(positionals, ", "));
    // What follows the arguments: a spec, or '' when the command takes nothing more.
    out += std::format("            Trailing = {}\n",
                       ps_quote(f.trailing ? ps_spec({.choices = {}, .complete = f.trailing_complete}) : ""));
    std::vector<std::string> subcommands;
    for (const auto& [name, summary] : f.subcommands) {
        subcommands.push_back(std::format("@({}, {})", ps_quote(name), ps_quote(summary)));
    }
    // A lone pair would collapse into two strings; the leading comma keeps it a list of one.
    out += std::format("            Subcommands = @({}{})\n", subcommands.size() == 1 ? "," : "",
                       join(subcommands, ", "));
    out += "        }\n";
}

std::string ps_script(std::span<const Command> commands) {
    const auto table = flat_table(commands);
    std::string out = header_line("PowerShell", "powershell");
    out += R"sh(# Install it with:
#   cx completions powershell >> $PROFILE

Register-ArgumentCompleter -Native -CommandName 'cx', 'cx.exe' -ScriptBlock {
    param($wordToComplete, $commandAst, $cursorPosition)

    $commands = [ordered]@{
)sh";
    for (const auto& f : table) {
        ps_command(out, f);
    }
    out += "    }\n    $globals = @(\n" + ps_options(global_options().options, "        ");
    out += R"sh(    )
    # The entry of an option in a list like $globals (case-sensitive), or $null.
    $find = {
        param($list, $name)
        foreach ($entry in $list) {
            if ($entry[0] -ceq $name) { return ,$entry }
        }
        return $null
    }

    # The words before the one being completed, without `cx` itself.
    $words = @($commandAst.CommandElements | Where-Object { $_.Extent.StartOffset -lt $cursorPosition } |
        Select-Object -Skip 1 | ForEach-Object { $_.Extent.Text })
    if ($wordToComplete -ne '' -and $words.Count -gt 0) {
        $words = @($words | Select-Object -SkipLast 1)
    }
    $prefix = $wordToComplete
    $assign = ''
    $option = $null
    if ($wordToComplete -match '^(--[^=]+)=(.*)$') {
        $option = $Matches[1]
        $prefix = $Matches[2]
        $assign = "$option="
    }

    $results = [System.Collections.Generic.List[System.Management.Automation.CompletionResult]]::new()
    $add = {
        param($text, $tip, $type)
        if ($text -like "$prefix*") {
            if (-not $tip) { $tip = $text }
            $results.Add([System.Management.Automation.CompletionResult]::new("$assign$text", $text, $type, $tip))
        }
    }
    # Completes a value from its spec; files and directories are left to PowerShell.
    $value = {
        param($spec)
        $kind, $rest = $spec -split ':', 2
        switch ($kind) {
            'c' { foreach ($v in $rest -split ' ') { & $add $v $v 'ParameterValue' } }
            'x' {
                if ($rest -eq 'command') {
                    foreach ($name in $commands.Keys) {
                        if (-not $name.Contains(' ')) { & $add $name $commands[$name].Summary 'ParameterValue' }
                    }
                }
                foreach ($v in @(& cx __complete $rest @words 2>$null)) {
                    if ($v) { & $add $v $v 'ParameterValue' }
                }
            }
        }
    }

    # The command: the first word that isn't a global option.
    $command = $null
    $i = 0
    for (; $i -lt $words.Count; $i++) {
        $w = $words[$i]
        if ($w -eq '--color') { $i++; continue }
        if ($w.StartsWith('-')) { continue }
        $command = $w
        break
    }
    if ($null -eq $command) {
        if ($option -eq '--color' -or ($null -eq $option -and $words.Count -gt 0 -and $words[-1] -eq '--color')) {
            & $value (& $find $globals '--color')[2]
        } elseif ($prefix.StartsWith('-')) {
            foreach ($entry in $globals) { & $add $entry[0] $entry[1] 'ParameterName' }
        } else {
            & $value 'x:command'
        }
        return $results
    }
    $info = $commands[$command]
    if ($null -eq $info) { return $results }

    # Subcommands, then: is the word being completed an option's value, or the n-th argument?
    $n = 0
    $pending = $null
    for ($j = $i + 1; $j -lt $words.Count; $j++) {
        $w = $words[$j]
        if ($null -ne $pending) { $pending = $null; continue }
        if ($w -eq '--') { $n = [int]::MaxValue; break }
        if ($w.StartsWith('-')) {
            $known = & $find $info.Options $w
            if ($null -ne $known -and $known[2] -ne '') { $pending = $w }
            continue
        }
        if ($n -eq 0 -and $null -ne (& $find $info.Subcommands $w)) {
            $command = "$command $w"
            $info = $commands[$command]
            continue
        }
        $n++
    }
    if ($null -ne $option) { $pending = $option }
    if ($null -ne $pending) {
        $known = & $find $info.Options $pending
        if ($null -ne $known) { & $value $known[2] }
    } elseif ($prefix.StartsWith('-')) {
        foreach ($entry in $info.Options) { & $add $entry[0] $entry[1] 'ParameterName' }
    } elseif ($n -eq 0 -and $info.Subcommands.Count -gt 0) {
        foreach ($entry in $info.Subcommands) { & $add $entry[0] $entry[1] 'ParameterValue' }
    } else {
        $spec = if ($n -lt $info.Positionals.Count) { $info.Positionals[$n] } else { $info.Trailing }
        & $value $spec
    }
    return $results
}
)sh";
    return out;
}

// --- cx __complete -----------------------------------------------------------------

/** @brief The member `-p`/`--package` names in `words`, if any. */
std::optional<std::string> package_option(std::span<const std::string> words) {
    std::optional<std::string> found;
    for (std::size_t i = 0; i < words.size(); ++i) {
        const auto& w = words[i];
        if (w == "--") {
            break;
        }
        // bash splits `--package=x` into three words.
        const bool split = i + 2 < words.size() && words[i + 1] == "=";
        if ((w == "-p" || w == "--package") && i + 1 < words.size()) {
            found = split ? words[i + 2] : words[i + 1];
        } else if (w.starts_with("--package=")) {
            found = w.substr(10);
        } else if (w.starts_with("-p") && w.size() > 2 && w[2] != '-') {
            found = w.substr(2);
        }
    }
    return found;
}

/** @brief The packages a command run in `project` works on, as load_context() picks them. */
std::vector<const Manifest*> selected_packages(const Project& project, const std::optional<std::string>& member) {
    std::vector<const Manifest*> out;
    if (!project.workspace) {
        if (project.package) {
            out.push_back(&*project.package);
        }
        return out;
    }
    for (const auto& m : project.workspace->members) {
        const bool wanted = member              ? m.name == *member
                            : project.at_workspace_root ? true
                                                        : project.package && m.name == project.package->name;
        if (wanted) {
            out.push_back(&m);
        }
    }
    return out;
}

std::optional<Target::Kind> target_kind(Complete kind) {
    switch (kind) {
    case Complete::Bin: return Target::Kind::Bin;
    case Complete::Example: return Target::Kind::Example;
    case Complete::Bench: return Target::Kind::Bench;
    case Complete::Test: return Target::Kind::Test;
    case Complete::Fuzz: return Target::Kind::Fuzz;
    default: return std::nullopt;
    }
}

constexpr std::array<std::pair<Complete, std::string_view>, 11> kKindNames{{
    {Complete::Bin, "bin"},
    {Complete::Example, "example"},
    {Complete::Bench, "bench"},
    {Complete::Test, "test"},
    {Complete::Fuzz, "fuzz"},
    {Complete::Member, "package"},
    {Complete::Feature, "feature"},
    {Complete::Profile, "profile"},
    {Complete::Dependency, "dependency"},
    {Complete::Locked, "locked"},
    {Complete::Command, "command"},
}};

} // namespace

Result<Shell> parse_shell(std::string_view name) {
    if (name == "bash") {
        return Shell::Bash;
    }
    if (name == "zsh") {
        return Shell::Zsh;
    }
    if (name == "fish") {
        return Shell::Fish;
    }
    if (name == "powershell" || name == "pwsh") {
        return Shell::PowerShell;
    }
    return fail("cx has no completions for the shell `{}`; use `bash`, `zsh`, `fish` or `powershell`", name);
}

std::vector<std::string> shell_names() { return {"bash", "zsh", "fish", "powershell"}; }

const args::Command& global_options() {
    static const Command globals{
        "",
        "",
        {},
        {{"quiet", 'q', "", "Do not print cx status messages"},
         {.long_name = "verbose",
          .short_name = 'v',
          .value_name = "",
          .help = "Print the commands cx runs",
          .details = "Also its HTTP requests, and the full output of CMake and the build tool."},
         {"color", 0, "WHEN", "Use colors: auto (default), always or never", false, false, {"auto", "always", "never"}},
         {"offline", 0, "", "Never use the network; use cached registry data and git clones"},
         {.long_name = "list",
          .value_name = "",
          .help = "List commands, aliases and external `cx-*` commands",
          .details = "See [Aliases and external commands](../extending.md)."},
         {.long_name = "version",
          .short_name = 'V',
          .value_name = "",
          .help = "Print cx's version",
          .details = "`cx version` prints the package's version instead."},
         {.long_name = "help",
          .short_name = 'h',
          .value_name = "",
          .help = "Print help",
          .details = "`--help` with the commands' descriptions and the options' details, `-h` without."}},
        std::nullopt};
    return globals;
}

std::string script(Shell shell, std::span<const args::Command> commands) {
    switch (shell) {
    case Shell::Bash: return bash_script(commands);
    case Shell::Zsh: return zsh_script(commands);
    case Shell::Fish: return fish_script(commands);
    case Shell::PowerShell: return ps_script(commands);
    }
    return {};
}

std::string_view kind_name(args::Complete kind) {
    const auto it = std::ranges::find(kKindNames, kind, &std::pair<Complete, std::string_view>::first);
    return it == kKindNames.end() ? std::string_view{} : it->second;
}

std::optional<args::Complete> parse_kind(std::string_view name) {
    const auto it = std::ranges::find(kKindNames, name, &std::pair<Complete, std::string_view>::second);
    if (it == kKindNames.end()) {
        return std::nullopt;
    }
    return it->first;
}

std::vector<std::string> candidates(args::Complete kind, std::span<const std::string> words,
                                    const std::filesystem::path& cwd) {
    if (!is_dynamic(kind)) {
        return {};
    }
    auto project = find_project(cwd);
    if (!project) {
        return {};
    }
    std::set<std::string> out;
    const auto packages = selected_packages(*project, package_option(words));
    const Manifest* root = project->workspace ? &project->workspace->manifest
                           : project->package ? &*project->package
                                              : nullptr;
    if (const auto target = target_kind(kind)) {
        for (const auto* m : packages) {
            if (auto layout = scan_layout(*m)) {
                for (const auto* t : layout->of(*target)) {
                    out.insert(t->name);
                }
            }
        }
    }
    switch (kind) {
    case Complete::Member:
        if (project->workspace) {
            for (const auto& m : project->workspace->members) {
                out.insert(m.name);
            }
        } else if (project->package) {
            out.insert(project->package->name);
        }
        break;
    case Complete::Feature:
        for (const auto* m : packages) {
            for (const auto& [feature, _] : m->features) {
                out.insert(feature);
            }
            for (const auto& d : m->dependencies) {
                if (d.optional) {
                    out.insert(d.name);
                }
            }
        }
        break;
    case Complete::Profile:
        out.insert({"debug", "release", "coverage", "fuzz"});
        if (root != nullptr) {
            for (const auto& [name, _] : root->profiles) {
                out.insert(name);
            }
        }
        break;
    case Complete::Dependency:
        for (const auto* m : packages) {
            for (const auto* list : {&m->dependencies, &m->dev_dependencies, &m->build_dependencies}) {
                for (const auto& d : *list) {
                    out.insert(d.name);
                }
            }
        }
        break;
    case Complete::Locked: {
        const auto dir = project->workspace ? project->workspace->root : root != nullptr ? root->root : cwd;
        if (auto lock = load_lockfile(dir / "cx.lock")) {
            std::set<std::string> own;
            if (project->workspace) {
                for (const auto& m : project->workspace->members) {
                    own.insert(m.name);
                }
            } else if (project->package) {
                own.insert(project->package->name);
            }
            for (const auto& p : lock->packages) {
                if (!own.contains(p.name)) {
                    out.insert(p.name);
                }
            }
        }
        break;
    }
    default: break;
    }
    return {out.begin(), out.end()};
}

} // namespace cx::completions
