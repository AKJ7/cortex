/**
 * @file why_settings.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx why --define/--flag/--toolchain/--source`: which setting puts a define, flag or compiler into a build.
 *
 * Like `cx why <package>`, everything here reads what a build would use (the resolution,
 * the profile, the toolchain and the configuration files) and never configures. Each answer
 * is a chain of origins: the setting that adds the value, with its file and line, then what
 * passed it on (a profile's `inherits`) or what it overrode (a configuration file over
 * cx.toml, `CXX` over both). `--source` also shows the compile command from
 * `compile_commands.json` when a build has written one.
 */
#pragma once

#include "cx/buildsys/lints.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/json.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/profile.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::why_settings {

/** @brief One link of an origin chain. */
struct Step {
    /** How it relates to the value: "set by", "inherited by", "chosen by", "overrides", "enabled by". */
    std::string relation;
    /** The setting as written, e.g. `[profile.asan] sanitizers = ["address"]`. */
    std::string text;
    /** Where: `cx.toml:41`, `.cx/config.toml:3`, "environment", or "" when nothing more can be said. */
    std::string location = {};
};

/** @brief Why one define, flag or compiler is part of a build. */
struct Explanation {
    /** What is explained: `NDEBUG`, `-fsanitize=address`, `C++ compiler: ...`. */
    std::string subject;
    /** The origins, the setting that adds it first. */
    std::vector<Step> steps = {};
    /** Which code it reaches, e.g. "every package (members and dependencies)"; "" for compilers. */
    std::string applies_to = {};
    /** The packages it reaches; empty with `every_package`. */
    std::vector<std::string> packages = {};
    bool every_package = false;
    /** The language whose sources get it; nullopt for every language. */
    std::optional<Language> language = std::nullopt;
};

/** @brief What a build would use, for explaining its settings. */
struct Context {
    const Resolution& resolution;
    /** Every package's layout (`build_model::scan_layouts`). */
    const std::map<std::string, PackageLayout>& layouts;
    /** The selected profile (`--release`, `--profile`). */
    const Profile& profile;
    /** The compiler families whose warning flags count (`[lints]`): the C++ compiler's, else GCC and Clang. */
    std::vector<lints::Compiler> compilers = {lints::Compiler::Gcc, lints::Compiler::Clang};
    /** Whether `--deny-warnings` or `CX_DENY_WARNINGS` is on. */
    bool deny_warnings_flag = false;
};

/**
 * @brief Every define a build adds to some package, and why.
 *
 * Covers `NDEBUG` (CMake's Release build type), `[build] defines` of every package, the
 * profile's `defines` (with `inherits`), enabled features' `CX_FEATURE_*` macros (with what
 * enabled each feature) and static libraries' `<ID>_STATIC_DEFINE`.
 *
 * @param context The build
 * @return The explanations, in a stable order
 */
std::vector<Explanation> all_defines(const Context& context);

/**
 * @brief Every compile or link flag cx adds to some package, and why.
 *
 * Covers the language standard, the profile (opt-level, debug info, sanitizers, LTO,
 * coverage, fuzzing, reproducible output, `flags`, `link-flags`, with `inherits`), CMake's
 * build type defaults, `[build] flags` and `link-flags` of every package, the members'
 * `[lints]` and `deny-warnings`.
 *
 * @param context The build
 * @return The explanations, in a stable order
 */
std::vector<Explanation> all_flags(const Context& context);

/**
 * @brief Whether a define or flag as asked for (`NDEBUG`, `-fsanitize=address`) is the one explained.
 *
 * A define matches with or without its value; a flag matches exactly, as a prefix (`-O`), or
 * as one of a list (`-fsanitize=address` in `-fsanitize=address,undefined`).
 *
 * @param subject The explained define or flag
 * @param query What was asked for
 * @param define Whether these are defines
 * @return True when it matches
 */
bool matches(std::string_view subject, std::string_view query, bool define);

/**
 * @brief Where the C and C++ compilers of a build come from.
 *
 * @param root The root manifest
 * @param config The configuration
 * @param toolchain The toolchain resolved from them (never downloading)
 * @return Two explanations: the C++ compiler, then the C compiler
 */
std::vector<Explanation> explain_toolchain(const Manifest& root, const config::Config& config,
                                           const Toolchain& toolchain);

/** @brief What compiles a source file, and with which settings. */
struct SourceAnswer {
    /** The target, as text: "the library of `app` (CMake target `cx_app`)". */
    std::string target;
    /** The package whose target it is. */
    std::string package;
    /** Every define and flag that reaches the target. */
    std::vector<Explanation> settings;
    /** The compile command from `compile_commands.json`; "" when the build hasn't written one. */
    std::string command = {};
};

/**
 * @brief What compiles a source file, and every setting that reaches it.
 *
 * @param context The build
 * @param file The source file, absolute
 * @param compile_commands The build's `compile_commands.json`, if it has one
 * @return The answer, or an error if no member or dependency compiles `file`
 */
Result<SourceAnswer> explain_source(const Context& context, const std::filesystem::path& file,
                                    const std::optional<std::filesystem::path>& compile_commands);

/**
 * @brief The text `cx why` prints: one block per explanation.
 *
 * @param explanations The explanations
 * @return The text, ending in a newline
 */
std::string format(const std::vector<Explanation>& explanations);

/**
 * @brief The explanations as the `settings` of a `why-setting` message (`--message-format json`).
 *
 * @param explanations The answer
 * @return An array of objects: `subject`, `chain` (`relation`, `text`, `location`), `applies_to`,
 *         `every_package` and `packages`
 */
json::Value to_json(const std::vector<Explanation>& explanations);

} // namespace cx::why_settings
