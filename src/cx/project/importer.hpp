/**
 * @file importer.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx init --from`: drafting a cx.toml from an existing project.
 *
 * Reads an existing CMakeLists.txt or vcpkg.json and drafts a cx.toml from it. Nothing
 * is evaluated or run: CMake is tokenized and read command by command, with only simple
 * variables expanded. Whatever can't be translated faithfully becomes a note, printed
 * and written into the manifest, instead of a guess.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::importer {

/// One dependency of the draft.
struct DependencyDraft {
    enum class Source { System, Vcpkg, Git, Path };
    std::string name; ///< The cx dependency name.
    Source source = Source::System;
    std::string package; ///< find_package name (System, Vcpkg); empty means `name`.
    std::string port;    ///< vcpkg port (Vcpkg); empty means `name`.
    std::string url;     ///< git URL (Git) or path (Path, relative to the package).
    std::optional<std::string> tag;
    std::optional<std::string> rev;
    std::optional<std::string> branch;
    std::optional<std::string> version; ///< System: the version find_package (or pkg-config) asks for.
    /** System: the pkg-config module, from `pkg_check_modules(... IMPORTED_TARGET ...)`. */
    std::optional<std::string> pkg_config;
    std::vector<std::string> components;
    std::vector<std::string> features; ///< Vcpkg: the port's features.
    bool default_features = true;
    std::vector<std::string> targets;
    std::vector<std::string> options; ///< KEY=VALUE CMake options (Git, Path).
    bool dev = false;
    std::optional<std::string> platform; ///< `cfg(...)`, for `[target.'cfg(...)'.dependencies]`.
    std::vector<std::string> comments;   ///< Written above the dependency's line.
};

struct BinDraft {
    std::string name;
    std::string path; ///< Relative to the package, with `/`.
};

/// What an importer found, in cx's terms.
struct Draft {
    std::optional<std::string> name;
    std::optional<std::string> version;
    std::optional<std::string> description;
    std::optional<std::string> license;
    std::optional<Language> language;
    std::optional<int> standard;
    std::optional<std::string> lib_kind; ///< "shared" when the library is a shared one.
    std::vector<BinDraft> bins;
    std::vector<std::string> defines;
    std::vector<std::string> flags;
    std::vector<std::string> link_flags;
    std::vector<std::string> link_libraries;
    std::vector<std::string> include_dirs; ///< Relative to the package, with `/`.
    std::vector<DependencyDraft> dependencies;
    /// What wasn't translated, each "<file>:<line>: <what and why>".
    std::vector<std::string> notes;
    /// The files read, relative to the package (for the manifest's header).
    std::vector<std::string> sources;
};

/// Reads `file` (a CMakeLists.txt, following add_subdirectory) for a package whose root is
/// `package_dir`.
Result<Draft> from_cmake(const std::filesystem::path& file, const std::filesystem::path& package_dir);

/// Reads a vcpkg.json manifest. `file` names it in notes.
Result<Draft> from_vcpkg(std::string_view json_text, std::string_view file = "vcpkg.json");

/// Combines drafts: the first that has a package field wins it; vcpkg ports replace the
/// find_package (system) dependencies they provide.
Draft merge(std::vector<Draft> drafts);

/// The cx.toml text. `fallback_name` is used when the draft has no valid package name;
/// `author` (from `--author-from`) goes into `package.authors`.
std::string to_toml(const Draft& draft, std::string_view fallback_name, const std::optional<Author>& author = {});

/// A vcpkg `platform` expression (`windows & !arm64`) as a cx `cfg(...)`, or nothing when
/// it uses a term cx has no equivalent for (`uwp`, `static`, ...).
std::optional<std::string> vcpkg_platform(std::string_view expression);

/**
 * @brief Turns a foreign package name into one cx accepts: letters, digits, `-` and `_`, starting with a letter.
 *
 * @param text The name
 * @return The name for cx, or nullopt when it has no letter to start with
 */
std::optional<std::string> package_name(std::string_view text);

/**
 * @brief Reads an upstream version as semver: `v1.2` is `1.2.0`; a fourth number is dropped.
 *
 * @param text The upstream version
 * @return The semver text, or nullopt when it isn't a version cx can use
 */
std::optional<std::string> semver_of(std::string_view text);

/**
 * @brief The CMake targets of a well-known library.
 *
 * @param port Its vcpkg port name
 * @return The targets to link, empty for a library cx doesn't know
 */
std::vector<std::string> known_targets(std::string_view port);

/// CMake's command syntax: one command and its arguments, before variable expansion.
struct CMakeArgument {
    std::string text;
    bool quoted = false; ///< Quoted or bracket arguments aren't split at `;`.
};
struct CMakeCommand {
    std::string name; ///< Lowercase: CMake command names are case-insensitive.
    std::vector<CMakeArgument> arguments;
    int line = 0;
};

/// Tokenizes CMake code: comments, quoted, bracket and unquoted arguments.
Result<std::vector<CMakeCommand>> tokenize_cmake(std::string_view text);

} // namespace cx::importer
