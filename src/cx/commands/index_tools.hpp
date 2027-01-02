/**
 * @file index_tools.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Maintaining an index of upstream libraries: `cx index init`, `import`, `lint`, `check`, `bump`,
 * `overlay`, `archives` and `site`.
 *
 * They work on a local index directory (a checkout of the index's repository). Entries point at
 * upstream's archives, so these commands are what downloads them, hashes them and tries them out.
 */
#pragma once

#include "cx/formats/ar.hpp"
#include "cx/project/cfg.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/index_import.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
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
    /** The index directory; unused with `registry`. */
    std::filesystem::path index = {};
    /** The URL of a registry to take the version from instead, and the keys that sign its index. */
    std::optional<std::string> registry = std::nullopt;
    std::vector<std::string> keys = {};
    std::string name;
    Version version;
    /** The profiles to build, in order. */
    std::vector<std::string> profiles = {"debug", "release"};
    /** `--target`. */
    std::optional<std::string> target = std::nullopt;
    /** The header the test program includes; nullopt lets cx choose one, `""` includes none. */
    std::optional<std::string> header = std::nullopt;
    /** Also build without the default features, and with all of them, when the version has features. */
    bool feature_sets = false;
    /** Also link every object of the package's libraries; otherwise only with an overlay's own CMakeLists.txt. */
    bool link_all = false;
    /** Build in a container without a network or other libraries. */
    bool isolated = false;
    /** The container's image; nullopt is cx's own. */
    std::optional<std::string> image = std::nullopt;
    /** Build jobs of the cx that builds the program; nullopt leaves it to the configuration. */
    std::optional<std::size_t> build_jobs = std::nullopt;
    /** Variables with secrets, which the build doesn't get. */
    std::vector<std::string> hidden_variables = {};
};

/**
 * @brief Builds a version the way a user would: as a dependency of a small program that includes a header.
 *
 * Nothing of it comes from a cache, so its archive is downloaded (and checked) again. The program is built
 * by another cx process, in a temporary directory with a registry cache of its own, so that several checks can
 * run at the same time. It then links every object of the package's libraries (see `link_all`), and once more
 * with the package's dependencies listed next to it, as many projects do.
 *
 * @param options What to build
 * @return Whether every profile built, or an error when the check itself couldn't run
 */
Result<bool> check(const CheckOptions& options);

/**
 * @brief The name of the platform a check is for.
 *
 * @param target `--target`; nullopt is the host
 * @return The target, or `provision::host_platform()`'s name
 */
std::string check_platform(const std::optional<std::string>& target);

/** @brief A symbol that no object or library defines. */
struct UndefinedSymbol {
    std::string name;
    /** The source files that use it, as far as the linker says. */
    std::vector<std::string> users;

    friend bool operator==(const UndefinedSymbol&, const UndefinedSymbol&) = default;
};

/**
 * @brief Finds the undefined symbols in what a linker printed: GNU ld, lld, Apple's and MSVC's.
 *
 * @param output The output
 * @return The symbols in its order; empty when it says something else
 */
std::vector<UndefinedSymbol> undefined_symbols(std::string_view output);

/**
 * @brief One symbol for each object in static libraries, which makes a linker take all of them.
 *
 * A symbol that several objects define doesn't tell them apart, so an object with nothing else is left out.
 * So is one with a `main` function, which would clash with the program's.
 *
 * @param libraries The symbol indexes of the libraries
 * @return The symbols
 */
std::vector<std::string> pulling_symbols(const std::vector<std::vector<ar::Symbol>>& libraries);

/** @brief What a check's result depends on, besides the index. */
struct CheckSetup {
    /** The compilers with their versions, or the container's image. */
    std::string compiler;
    std::string platform;
    std::string cx_version;
};

/**
 * @brief A hash over everything that could change a check's result.
 *
 * It covers the version's entry and its overlay files as they are on disk. Of the packages it depends on, directly
 * or not, it covers every version, because a new one may be chosen.
 *
 * @param options What is checked
 * @param setup Where
 * @return The hash, or an error when a part of it can't be read: then the package has to be checked
 */
Result<std::string> check_fingerprint(const CheckOptions& options, const CheckSetup& setup);

/** @brief What check_all() does. */
struct BatchOptions {
    /** In order. All are of one index directory. */
    std::vector<CheckOptions> checks;
    /** Packages at once. */
    std::size_t jobs = 1;
    /** Skip what passed before, when nothing that could change the result is different. */
    bool resume = false;
    /** Write the results into the index's `checks.toml`. */
    bool record = false;
    /** Where the output goes with more than one job. */
    std::filesystem::path logs = {};
};

/** @brief How check_all() went. */
struct BatchResult {
    std::size_t passed = 0;
    std::size_t skipped = 0;
    /** What failed, as messages name it: "`fmt` 11.1.4 for aarch64-linux-gnu". */
    std::vector<std::string> failed;
};

/**
 * @brief Checks versions of an index directory, several at once if asked, and remembers those that pass.
 *
 * @param options What to check
 * @return The results, or an error when a check couldn't run (with one job) or a result can't be written
 */
Result<BatchResult> check_all(const BatchOptions& options);

/** @brief The shapes of `cx index overlay`. */
enum class OverlayShape {
    /** Headers only: an INTERFACE library. */
    HeaderOnly,
    /** A static library of listed sources. */
    Sources,
    /** Upstream's own CMake project, in a subdirectory. */
    Subdirectory,
};

/** @brief What an overlay's CMakeLists.txt is made of. */
struct OverlayPlan {
    OverlayShape shape = OverlayShape::HeaderOnly;
    /** The target, without its namespace. */
    std::string target;
    /** Whether it is C, and has C++ sources. */
    bool c = false;
    bool cxx = true;
    /** Source files and include directories, relative to the sources, with `/`. */
    std::vector<std::string> sources = {};
    std::vector<std::string> includes = {};
    std::string subdirectory = {};
    bool threads = false;
    bool math = false;
};

/**
 * @brief The CMakeLists.txt of an overlay.
 *
 * @param plan What it is made of
 * @return The text
 */
std::string overlay_text(const OverlayPlan& plan);

/** @brief What `cx index overlay` does. */
struct OverlayOptions {
    std::filesystem::path index;
    std::string name;
    /** The version; nullopt is the newest. */
    std::optional<std::string> version = std::nullopt;
    bool header_only = false;
    /** Globs of source files. */
    std::vector<std::string> sources = {};
    std::vector<std::string> includes = {};
    std::optional<std::string> subdirectory = std::nullopt;
    bool threads = false;
    bool math = false;
    /** The branch or commit whose entries are published; nullopt finds the repository's default branch. */
    std::optional<std::string> since = std::nullopt;
};

/**
 * @brief Writes the CMakeLists.txt of an entry's overlay, with its checksum and target in the entry.
 *
 * Without a shape, it brings the entry's checksums up to date with an overlay that is there, or else looks at
 * the sources and proposes a command.
 *
 * @param options The package and the shape
 * @return Nothing, or an error for a published entry, or when the sources don't fit the shape
 */
Result<void> overlay(const OverlayOptions& options);

/**
 * @brief The source files that an overlay's CMakeLists.txt names, relative to the sources.
 *
 * @param text The CMakeLists.txt
 * @return The files, sorted
 */
std::vector<std::string> listed_sources(std::string_view text);

/** @brief A version of a package. */
struct Subject {
    std::string name;
    Version version;
};

/**
 * @brief The entries of an index where the current branch left another one.
 *
 * @param index The index directory, inside a git repository
 * @param since The branch or commit
 * @return Every package's versions by name, or an error when git doesn't know `since`
 */
Result<std::map<std::string, std::vector<registry::IndexVersion>>> versions_at(const std::filesystem::path& index,
                                                                               const std::string& since);

/**
 * @brief The newest version of every package that builds on a platform, for `cx index check --all`.
 *
 * @param index The index directory
 * @param platform Where they would be built
 * @return The versions by name, or an error when the index can't be read
 */
Result<std::vector<Subject>> newest_versions(const std::filesystem::path& index, const cfg::Platform& platform);

/**
 * @brief The newest versions of the packages that depend on others directly.
 *
 * @param index The index directory
 * @param subjects The packages they depend on, which aren't in the result themselves
 * @param platform Where they would be built
 * @return The versions by name, or an error when the index can't be read
 */
Result<std::vector<Subject>> dependents_of(const std::filesystem::path& index, const std::vector<Subject>& subjects,
                                           const cfg::Platform& platform);

/** @brief Something lint() found. */
struct Problem {
    /** The rule's name: `no-license`. */
    std::string rule;
    /** What is wrong and how to solve it. */
    std::string message;
};

/**
 * @brief Checks the entries of an index without building anything, for `cx index lint`.
 *
 * @param index The index directory
 * @param since Only look at what changed since this branch or commit, and at whether published versions
 *              stayed as they were; nullopt looks at every version that isn't yanked
 * @return What is wrong, by package, or an error when the index can't be read
 */
Result<std::vector<Problem>> lint(const std::filesystem::path& index, const std::optional<std::string>& since);

/** @brief What archives() found. */
struct ArchiveReport {
    /** How many archives are as the index says. */
    std::size_t good = 0;
    /** A sentence for each that changed or can't be downloaded. */
    std::vector<std::string> problems;
};

/**
 * @brief Downloads upstream's archives and compares them with their checksums, for `cx index archives`.
 *
 * @param index The index directory
 * @param out Keep the good ones as `<out>/archives/<sha256>`, and skip those that are there already
 * @return The result, or an error when the index can't be read or a file can't be written
 */
Result<ArchiveReport> archives(const std::filesystem::path& index, const std::optional<std::filesystem::path>& out);

/**
 * @brief The versions a branch of the index's repository adds or changes, for `cx index check --changed-since`.
 *
 * Yanked versions, and those that don't build on `platform` by their own account, are left out. A published
 * version whose archive changed gets a warning: projects have its checksum in their lockfiles.
 *
 * @param index The index directory, inside a git repository; uncommitted changes count
 * @param since The branch or commit to compare with, from where the current one left it
 * @param platform Where they would be built
 * @return The versions by name, or an error when git doesn't know `since`
 */
Result<std::vector<Subject>> changed_versions(const std::filesystem::path& index, const std::string& since,
                                              const cfg::Platform& platform);

/**
 * @brief `cx index revise`: copies a version's current entry, with its overlay, as the version's next revision.
 *
 * The published entry stays as it is, for the lockfiles that have it; the repair is made in the copy.
 *
 * @param index The index directory
 * @param name The package
 * @param version The version; nullopt is the newest
 * @return The new revision, or an error when the index doesn't have the version
 */
Result<int> revise(const std::filesystem::path& index, const std::string& name,
                   const std::optional<std::string>& version);

/** @brief What `cx index check --pending` does. */
struct WorkerOptions {
    /** The registry's name in the configuration; nullopt is the default one. */
    std::optional<std::string> registry = std::nullopt;
    std::vector<std::string> profiles = {"debug", "release"};
    /** `--target`. */
    std::optional<std::string> target = std::nullopt;
    /** As in CheckOptions. */
    bool isolated = false;
    std::optional<std::string> image = std::nullopt;
    /** Ask again after this many seconds, forever; nullopt stops when nothing is left. */
    std::optional<std::int64_t> every = std::nullopt;
};

/**
 * @brief Builds the versions a `cx-registry` has no result for on this platform, and reports the results.
 *
 * A check that couldn't run (a download that failed) is not reported, so that it is tried again.
 *
 * @param options Which registry and platform
 * @return How many versions were checked, or an error when this machine can't build any program or the
 *         registry refuses
 */
Result<std::size_t> check_pending(const WorkerOptions& options);

/**
 * @brief Reads the answer of `GET /api/v1/checks/pending`.
 *
 * @param text The body
 * @param origin Names it in errors
 * @return The versions in its order, or an error for a malformed answer
 */
Result<std::vector<Subject>> parse_pending(std::string_view text, std::string_view origin);

/**
 * @brief The files of a new index repository.
 *
 * @return Their texts by path
 */
std::map<std::string, std::string> repository_files();

/**
 * @brief Writes repository_files() into a directory, for `cx index init`.
 *
 * @param dir The directory, which may exist
 * @return Nothing, or an error when one of the files exists
 */
Result<void> init(const std::filesystem::path& dir);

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

/**
 * @brief The packages whose newest version has an upstream archive, which bump() can look for newer ones of.
 *
 * @param index The index directory
 * @return Their names, sorted, or an error when the index can't be read
 */
Result<std::vector<std::string>> upstream_packages(const std::filesystem::path& index);

/** @brief What `cx index site` writes. */
struct SiteOptions {
    std::filesystem::path index;
    std::filesystem::path out;
    std::string base_url;
    std::string title;
    /** Download the newest version of every package for its README. */
    bool readmes = false;
    /** A directory of advisories, as `cx audit --db` reads it, to show on the packages' pages. */
    std::optional<std::filesystem::path> advisories = std::nullopt;
    /** The start page introduces cx. */
    bool intro = false;
    /** The index's repository on GitHub, without a final slash; or empty. */
    std::string repository = {};
    /** Checkouts of conan-center-index, vcpkg and xmake-repo, as `registry::load_outside` reads them. */
    std::optional<std::filesystem::path> outside = std::nullopt;
};

/**
 * @brief Writes the website of an index.
 *
 * @param options Where from and where to
 * @return The number of packages, or an error when the index or the output can't be used
 */
Result<std::size_t> site(const SiteOptions& options);

} // namespace cx::index_tools
