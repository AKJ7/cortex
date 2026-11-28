#include "cx/cli/args.hpp"

#include "cx/support/term.hpp"

#include <algorithm>

namespace cx::args {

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

Result<Matches> parse(const Command &command, std::span<const std::string> argv) {
    Matches m;
    const auto unexpected_argument = [&](const std::string &arg) {
        return fail("unexpected argument `{}` for `cx {}`; see `cx {} --help`", arg, command.name, command.name);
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
                return fail("`cx {}` does not accept arguments after `--`", command.name);
            }
            m.trailing_.assign(argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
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
                if (command.trailing_help) {
                    // `cx run foo bar` behaves like `cx run -- foo bar`.
                    m.trailing_.assign(argv.begin() + static_cast<std::ptrdiff_t>(i), argv.end());
                    break;
                }
                return fail("unexpected argument `{}` for `cx {}`", arg, command.name);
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
            return fail("missing required argument <{}> for `cx {}`", command.positionals[i].name, command.name);
        }
    }
    return m;
}

std::string help(const Command &command) {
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

    std::string out = command.summary + "\n\n" + header("Usage:") + " " + literal("cx " + command.name) + " " +
                      placeholder("[OPTIONS]");
    for (const auto &p : command.positionals) {
        out += " " + placeholder(p.required ? std::format("<{}>", p.name) : std::format("[{}]", p.name));
    }
    if (command.trailing_help) {
        out += " " + placeholder("[-- <ARGS>...]");
    }
    out += "\n";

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
    const auto option_row = [&](char short_name, std::string_view long_name, const std::string &value,
                                bool optional, std::string_view text) {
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
    };
    for (const auto &o : command.options) {
        option_row(o.short_name, o.long_name, o.value_name, o.optional_value, o.help);
    }
    option_row('h', "help", "", false, "Print help");
    return out;
}

} // namespace cx::args
