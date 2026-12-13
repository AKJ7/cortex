/**
 * @file template.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Project templates for `cx new --template`.
 *
 * A template is a directory with a `cx-template.toml`: its files are copied with
 * `{{name}}`-style placeholders replaced in their contents and names. Templates are data:
 * they never run code, so a template from an untrusted URL is as safe as downloading files.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::templates {

/** @brief The name of the file that makes a directory a template. */
inline constexpr std::string_view kTemplateFile = "cx-template.toml";

/** @brief A value a template asks for: `[placeholders.<name>]`. */
struct Placeholder {
    std::string name;
    /** The question asked on a terminal (default: the name). */
    std::optional<std::string> prompt = std::nullopt;
    /** The value used without a terminal, or when the answer is empty. */
    std::optional<std::string> default_value = std::nullopt;
};

/** @brief A template's `cx-template.toml` and where its files are. */
struct Template {
    std::filesystem::path dir;
    std::string description;
    /** Globs (relative to `dir`) of files that are not copied. */
    std::vector<std::string> exclude;
    /** Sorted by name. */
    std::vector<Placeholder> placeholders;
};

/** @brief Where a template comes from: a local directory or a git repository. */
struct Source {
    /** A local directory; empty for git sources. */
    std::filesystem::path dir;
    /** A git repository; `url` is empty for directories. */
    GitSource git;
    /** The template's subdirectory in the repository (`?dir=`). */
    std::string subdir;
};

/**
 * @brief Parses `cx-template.toml` text.
 *
 * @param text The file's contents
 * @param dir The template's directory
 * @return The template, or an error naming the invalid key
 */
Result<Template> parse(std::string_view text, const std::filesystem::path& dir);

/**
 * @brief Reads the template in `dir`.
 *
 * @param dir A directory with a `cx-template.toml`
 * @return The template, or an error if the file is missing or invalid
 */
Result<Template> load(const std::filesystem::path& dir);

/**
 * @brief The names of the templates built into cx (`cx new --template <name>`).
 *
 * @return The names, sorted: `embedded-cortex-m`
 */
std::vector<std::string_view> builtin_names();

/**
 * @brief A template built into cx, written to `<cache>/templates/<name>-<cx version>/` so it loads like any other.
 *
 * @param name A built-in template's name
 * @return Its directory, nullopt if cx has no template of that name, or an error writing it
 */
Result<std::optional<std::filesystem::path>> builtin(std::string_view name);

/**
 * @brief Tells what `text` names: a git URL (with an optional `?dir=` part) or a directory.
 *
 * A text with `://`, or one ending in `.git`, is a git URL; anything else is a directory
 * relative to the current one. Named templates are looked up before this.
 *
 * @param text The `--template` value or a `[templates]` entry
 * @param tag The `--tag` to check out (git only)
 * @param branch The `--branch` to check out (git only)
 * @param rev The `--rev` to check out (git only)
 * @return The source, or an error if more than one ref is given, or a ref with a directory
 */
Result<Source> parse_source(std::string_view text, const std::optional<std::string>& tag,
                            const std::optional<std::string>& branch, const std::optional<std::string>& rev);

/**
 * @brief Makes a template's directory available: a directory as it is, a git repository
 *        checked out in cx's cache (so `--offline` works with one used before).
 *
 * @param source Where the template comes from
 * @return The directory with `cx-template.toml`, or an error if it can't be fetched or found
 */
Result<std::filesystem::path> fetch(const Source& source);

/**
 * @brief Replaces every `{{key}}` of `values` in `text`; other `{{...}}` stay as they are.
 *
 * @param text File contents or a relative path
 * @param values Placeholder names and their values
 * @return The text with the placeholders replaced
 */
std::string substitute(std::string_view text, const std::map<std::string, std::string, std::less<>>& values);

/** @brief Asks for one placeholder's value on a terminal: the prompt and the default. */
using Ask = std::function<std::optional<std::string>(const Placeholder& placeholder)>;

/**
 * @brief Decides every placeholder's value: `--define`, else the answer to `ask`, else the default.
 *
 * @param tmpl The template
 * @param builtins `name`, `id`, `authors` and `year`, which `--define` can't change
 * @param defines The `--define KEY=VALUE` values
 * @param ask Asks on a terminal; nullopt without one
 * @return All values, or an error naming every placeholder without a value, or a `--define`
 *         the template doesn't declare
 */
Result<std::map<std::string, std::string, std::less<>>>
values(const Template& tmpl, const std::map<std::string, std::string, std::less<>>& builtins,
       const std::map<std::string, std::string, std::less<>>& defines, const std::optional<Ask>& ask);

/** @brief One file a template produces. */
struct File {
    /** Relative to the new project, placeholders already replaced. */
    std::filesystem::path path;
    std::string content;
    /** Copied unchanged: the file contains a NUL byte. */
    bool binary = false;
    /** The source file's permissions had an execute bit. */
    bool executable = false;
};

/**
 * @brief Lists the files a template produces, in path order.
 *
 * Skips `cx-template.toml`, `.git/` and the `exclude` globs.
 *
 * @param tmpl The template
 * @param values Every placeholder's value
 * @return The files, or an error if a file can't be read or two names become the same path
 */
Result<std::vector<File>> render(const Template& tmpl, const std::map<std::string, std::string, std::less<>>& values);

} // namespace cx::templates
