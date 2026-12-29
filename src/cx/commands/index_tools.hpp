/**
 * @file index_tools.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Maintaining an index of upstream libraries: `cx index import`, `check`, `bump` and `site`.
 *
 * All of them work on a local index directory (a checkout of the index's repository). Entries point at
 * upstream's archives, so these commands are what downloads them, hashes them and tries them out.
 */
#pragma once

#include "cx/registry/index.hpp"
#include "cx/registry/index_import.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::index_tools {

/** @brief Whether import() added an entry. */
enum class Imported {
    Added,
    /** The index has this version already. */
    Present,
    /** The port only stands for a library of the system; there's nothing to list. */
    System,
};

/**
 * @brief Downloads a recipe's archive, checks its hash, and adds its entry (and overlay) to an index.
 *
 * Patches are applied to the unpacked sources; the files they change become the entry's overlay. What
 * couldn't be translated is printed, and written above the entry as comments.
 *
 * @param index The index directory
 * @param recipe What the port or recipe says
 * @param dry_run Print the entry instead of writing anything
 * @return What happened, or an error when no archive matches the recorded hash
 */
Result<Imported> import(const std::filesystem::path& index, const registry::Recipe& recipe, bool dry_run);

/** @brief What `cx index check` builds. */
struct CheckOptions {
    std::filesystem::path index;
    std::string name;
    Version version;
    /** The profiles to build, in order. */
    std::vector<std::string> profiles = {"debug", "release"};
    /** `--target`. */
    std::optional<std::string> target = std::nullopt;
    /** The header the test program includes; nullopt lets cx choose one, `""` includes none. */
    std::optional<std::string> header = std::nullopt;
    /** Write the result into the index's `checks.toml`. */
    bool record = false;
};

/**
 * @brief Builds a version the way a user would: as a dependency of a small program that includes a header.
 *
 * Nothing of it comes from a cache, so its archive is downloaded (and checked) again. The program is built
 * by another cx process, in a temporary directory.
 *
 * @param options What to build
 * @return Whether every profile built, or an error when the check itself couldn't run
 */
Result<bool> check(const CheckOptions& options);

/**
 * @brief The header a test program can include: the one named after the package, or the only one there is.
 *
 * @param files The package's headers, relative to an include directory, with `/`
 * @param name The package's name
 * @return The header, or nullopt when none stands out
 */
std::optional<std::string> main_header(const std::vector<std::string>& files, std::string_view name);

/** @brief How the URL of an archive names its version. */
struct UpstreamPattern {
    /** The git repository whose tags are the releases (GitHub and GitLab archives). */
    std::optional<std::string> repository;
    /** What surrounds the version in a tag: `v` and nothing for `v1.2.3`. */
    std::string tag_prefix;
    std::string tag_suffix;
};

/**
 * @brief Finds the repository and the form of its tags in an archive's URL.
 *
 * @param url The archive's URL
 * @param version Upstream's version text, which the tag contains
 * @return The pattern; without a repository for other hosts
 */
UpstreamPattern upstream_pattern(std::string_view url, std::string_view version);

/**
 * @brief The newest release among a repository's tags.
 *
 * @param ls_remote What `git ls-remote --tags` printed
 * @param pattern The form of the tags
 * @param than Only versions newer than this one
 * @return Upstream's version text, or nullopt when nothing is newer; never a pre-release
 */
std::optional<std::string> newest_tag(std::string_view ls_remote, const UpstreamPattern& pattern, const Version& than);

/**
 * @brief Replaces a version in a URL or directory name, also written `1_2_3` or `1-2-3`.
 *
 * @param text The URL
 * @param from The version in it
 * @param to The new version
 * @return The new text, or nullopt when `from` isn't in it
 */
std::optional<std::string> replace_version(std::string_view text, std::string_view from, std::string_view to);

/** @brief What `cx index bump` does. */
struct BumpOptions {
    std::filesystem::path index;
    std::string name;
    /** Upstream's version text; nullopt finds the newest. */
    std::optional<std::string> version = std::nullopt;
    /** Build the new version, and take it back when that fails. */
    bool check = true;
    bool dry_run = false;
};

/**
 * @brief Adds upstream's newer release to a package: the newest entry with a new URL and checksum.
 *
 * @param options The package
 * @return The new version, nullopt when there is none, or an error (the index is then as it was)
 */
Result<std::optional<Version>> bump(const BumpOptions& options);

/** @brief What `cx index site` writes. */
struct SiteOptions {
    std::filesystem::path index;
    std::filesystem::path out;
    std::string base_url;
    std::string title;
    /** Download the newest version of every package for its README. */
    bool readmes = false;
};

/**
 * @brief Writes the website of an index.
 *
 * @param options Where from and where to
 * @return The number of packages, or an error when the index or the output can't be used
 */
Result<std::size_t> site(const SiteOptions& options);

} // namespace cx::index_tools
