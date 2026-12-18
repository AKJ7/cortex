/**
 * @file lints.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `[lints]`: the table of portable lints and the flags each compiler gets.
 */
#include "cx/buildsys/lints.hpp"

#include "cx/formats/toml.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::lints {

namespace {

using Level = LintsSpec::Level;
using Setting = LintsSpec::Setting;

/** @brief One portable lint: its flag on each compiler ("" or no numbers: the compiler lacks it). */
struct Lint {
    std::string_view name;
    std::string_view gcc;
    std::string_view clang;
    /** MSVC warning numbers. */
    std::array<int, 4> msvc;
    /** Only C++ sources get it (GCC warns about C++-only options on C sources). */
    bool cxx_only;
    /** The lowest level that turns it on; Default: no level adds it (the default set has it already, or it's opt-in).
     */
    Level level;
};

// Sorted by name. Numbers of 0 are unused slots. Adding a lint to a level changes that level's
// warnings, so do it in a release that says so; never add one to `default`.
constexpr std::array kLints{
    Lint{"cast-align", "cast-align", "cast-align", {}, false, Level::Pedantic},
    Lint{"cast-qual", "cast-qual", "cast-qual", {}, false, Level::Pedantic},
    Lint{"conversion", "conversion", "conversion", {4244, 4267}, false, Level::Strict},
    Lint{
        "deprecated-declarations", "deprecated-declarations", "deprecated-declarations", {4996}, false, Level::Default},
    Lint{"double-promotion", "double-promotion", "double-promotion", {}, false, Level::Pedantic},
    Lint{"duplicated-cond", "duplicated-cond", "", {}, false, Level::Pedantic},
    Lint{"float-equal", "float-equal", "float-equal", {}, false, Level::Default},
    Lint{"format", "format", "format", {}, false, Level::Default},
    Lint{"implicit-fallthrough", "implicit-fallthrough", "implicit-fallthrough", {5262}, false, Level::Strict},
    Lint{"logical-op", "logical-op", "", {}, false, Level::Pedantic},
    Lint{"maybe-uninitialized", "maybe-uninitialized", "", {}, false, Level::Default},
    Lint{"missing-declarations", "missing-declarations", "missing-prototypes", {}, false, Level::Pedantic},
    Lint{"missing-field-initializers",
         "missing-field-initializers",
         "missing-field-initializers",
         {},
         false,
         Level::Default},
    Lint{"non-virtual-dtor", "non-virtual-dtor", "non-virtual-dtor", {4265}, true, Level::Strict},
    Lint{"null-dereference", "null-dereference", "null-dereference", {}, false, Level::Pedantic},
    Lint{"old-style-cast", "old-style-cast", "old-style-cast", {}, true, Level::Pedantic},
    Lint{"overloaded-virtual", "overloaded-virtual", "overloaded-virtual", {}, true, Level::Strict},
    Lint{"pedantic", "pedantic", "pedantic", {}, false, Level::Default},
    Lint{"return-type", "return-type", "return-type", {4715}, false, Level::Default},
    Lint{"shadow", "shadow", "shadow", {4456, 4457, 4458, 4459}, false, Level::Strict},
    Lint{"sign-compare", "sign-compare", "sign-compare", {4018, 4389}, false, Level::Default},
    Lint{"sign-conversion", "sign-conversion", "sign-conversion", {4245, 4365}, false, Level::Strict},
    Lint{"switch-enum", "switch-enum", "switch-enum", {4061}, false, Level::Default},
    Lint{"undef", "undef", "undef", {4668}, false, Level::Pedantic},
    Lint{"uninitialized", "uninitialized", "uninitialized", {4700}, false, Level::Default},
    Lint{"unreachable-code", "", "unreachable-code", {4702}, false, Level::Default},
    Lint{"unused-but-set-variable", "unused-but-set-variable", "unused-but-set-variable", {}, false, Level::Default},
    Lint{"unused-function", "unused-function", "unused-function", {4505}, false, Level::Default},
    Lint{"unused-parameter", "unused-parameter", "unused-parameter", {4100}, false, Level::Default},
    Lint{"unused-variable", "unused-variable", "unused-variable", {4101, 4189}, false, Level::Default},
    Lint{"useless-cast", "useless-cast", "", {}, true, Level::Pedantic},
};

std::optional<std::reference_wrapper<const Lint>> find(std::string_view name) {
    const auto it = std::ranges::find(kLints, name, &Lint::name);
    return it == kLints.end() ? std::nullopt : std::optional{std::cref(*it)};
}

int rank(Level level) {
    switch (level) {
    case Level::None: return 0;
    case Level::Default: return 1;
    case Level::Strict: return 2;
    case Level::Pedantic: return 3;
    }
    return 0;
}

/** @brief The lint's flags for one compiler with one setting; empty when the compiler lacks it. */
std::vector<std::string> lint_flags(const Lint& lint, Compiler compiler, Setting setting) {
    std::vector<std::string> out;
    if (compiler == Compiler::Msvc) {
        const std::string_view prefix = setting == Setting::Allow ? "/wd" : setting == Setting::Deny ? "/we" : "/w1";
        for (const int number : lint.msvc) {
            if (number != 0) {
                out.push_back(std::format("{}{}", prefix, number));
            }
        }
        return out;
    }
    const auto flag = compiler == Compiler::Gcc ? lint.gcc : lint.clang;
    if (flag.empty()) {
        return out;
    }
    switch (setting) {
    case Setting::Allow: out.push_back(std::format("-Wno-{}", flag)); break;
    case Setting::Warn: out.push_back(std::format("-W{}", flag)); break;
    case Setting::Deny: out.push_back(std::format("-Werror={}", flag)); break;
    }
    return out;
}

} // namespace

std::vector<std::string_view> known_names() {
    std::vector<std::string_view> out;
    for (const auto& lint : kLints) {
        out.push_back(lint.name);
    }
    return out;
}

bool is_known(std::string_view name) { return find(name).has_value(); }

Result<LintsSpec::Level> parse_level(std::string_view text) {
    for (const auto level : {Level::None, Level::Default, Level::Strict, Level::Pedantic}) {
        if (text == to_string(level)) {
            return level;
        }
    }
    return fail("`lints.level` is \"{}\"; it must be \"none\", \"default\", \"strict\" or \"pedantic\"", text);
}

Result<LintsSpec::Setting> parse_setting(std::string_view name, std::string_view text) {
    if (text == "allow") {
        return Setting::Allow;
    }
    if (text == "warn") {
        return Setting::Warn;
    }
    if (text == "deny") {
        return Setting::Deny;
    }
    return fail("`lints.{}` is \"{}\"; it must be \"allow\", \"warn\" or \"deny\"", name, text);
}

std::string_view to_string(LintsSpec::Level level) {
    switch (level) {
    case Level::None: return "none";
    case Level::Default: return "default";
    case Level::Strict: return "strict";
    case Level::Pedantic: return "pedantic";
    }
    return "default";
}

bool is_default_set(const LintsSpec& spec) {
    return spec.level == Level::Default && spec.lints.empty() && spec.gcc_flags.empty() && spec.clang_flags.empty() &&
           spec.msvc_flags.empty();
}

std::vector<std::string> flags(const LintsSpec& spec, Compiler compiler, bool cxx) {
    std::vector<std::string> out;
    if (rank(spec.level) >= rank(Level::Default)) {
        if (compiler == Compiler::Msvc) {
            out.emplace_back("/W4");
        } else {
            out.insert(out.end(), {"-Wall", "-Wextra", "-Wpedantic"});
        }
    }
    const auto applies = [&](const Lint& lint) { return cxx || !lint.cxx_only; };
    for (const auto& lint : kLints) {
        if (rank(lint.level) > rank(Level::Default) && rank(spec.level) >= rank(lint.level) &&
            !spec.lints.contains(std::string{lint.name}) && applies(lint)) {
            const auto more = lint_flags(lint, compiler, Setting::Warn);
            out.insert(out.end(), more.begin(), more.end());
        }
    }
    for (const auto& [name, setting] : spec.lints) {
        if (const auto lint = find(name); lint && applies(lint->get())) {
            const auto more = lint_flags(lint->get(), compiler, setting);
            out.insert(out.end(), more.begin(), more.end());
        }
    }
    const auto& extra = compiler == Compiler::Gcc     ? spec.gcc_flags
                        : compiler == Compiler::Clang ? spec.clang_flags
                                                      : spec.msvc_flags;
    out.insert(out.end(), extra.begin(), extra.end());
    return out;
}

std::string to_toml(const LintsSpec& spec) {
    const auto list = [](const std::vector<std::string>& items) {
        std::string out = "[";
        for (const auto& item : items) {
            out += std::format("{}{}", out.size() == 1 ? "" : ", ", toml::quote(item));
        }
        return out + "]";
    };
    std::string out = std::format("[lints]\nlevel = \"{}\"\n", to_string(spec.level));
    if (spec.deny_warnings) {
        out += "deny-warnings = true\n";
    }
    for (const auto& [name, setting] : spec.lints) {
        out += std::format("{} = \"{}\"\n", name,
                           setting == Setting::Allow  ? "allow"
                           : setting == Setting::Deny ? "deny"
                                                      : "warn");
    }
    for (const auto& [compiler, extra] : {std::pair{"gcc", &spec.gcc_flags}, std::pair{"clang", &spec.clang_flags},
                                          std::pair{"msvc", &spec.msvc_flags}}) {
        if (!extra->empty()) {
            out += std::format("\n[lints.{}]\nflags = {}\n", compiler, list(*extra));
        }
    }
    return out;
}

std::string_view deny_flag(Compiler compiler) { return compiler == Compiler::Msvc ? "/WX" : "-Werror"; }

bool deny_from_env() {
    const char* value = std::getenv("CX_DENY_WARNINGS");
    if (value == nullptr) {
        return false;
    }
    std::string text{value};
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return !text.empty() && text != "0" && text != "false" && text != "no" && text != "off";
}

} // namespace cx::lints
