/**
 * @file cache.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx cache`: the entries of `<cache>` by kind, their last uses, and garbage collection.
 */
#pragma once

// Cache maintenance: what is in `<cache>` (CX_HOME, ~/.cache/cx), when
// each entry was last used, and removing what hasn't been used for a while.
//
// Entries, by kind:
//   registry   registry/<index>/src/<name>-<version>, .../archives/<name>-<version>.tar.gz
//   index      registry/<index>/index (cached index files; kept unless asked for)
//   git        git/db/<repo>, git/checkouts/<repo>/<commit>
//   artifacts  artifacts/<name>-<key> (compiled dependencies)
//   tools      tools/<tool>-<version>-<platform>
//   toolchains toolchains/<family>-<version>-<platform> (managed compilers)
//   install    install/<key> (build trees of `cx install`)
//
// cx records the entries it uses in memory and writes them to `<cache>/last-use.toml`
// once at the end of a run. File times are only the fallback: access times are
// unreliable (`noatime`), and artifacts are used by CMake, which touches
// `cx-artifact.used` instead.

#include "cx/resolve/lockfile.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cx::cache {

enum class Kind {
    Registry,
    Index,
    Git,
    Artifacts,
    Tools,
    Toolchains,
    Install,
    Scripts,
    Patched,
    Conan,
    StdModules,
    Runs,
    IndexChecks
};

std::string_view to_string(Kind kind);
Result<Kind> parse_kind(std::string_view text);
/// Every kind, in display order.
std::vector<Kind> all_kinds();

struct Entry {
    Kind kind = Kind::Registry;
    std::filesystem::path path;
    std::string key; // relative to the cache, with `/`: what last-use.toml records
    std::uintmax_t size = 0;
    std::int64_t last_use = 0; // seconds since the epoch
    bool superseded = false;   // a tool release cx no longer pins, or an interrupted compiler install
};

/**
 * @brief The lock file of an unpacked registry package, held while it's unpacked or removed.
 *
 * @param unpacked `<cache>/registry/<index>/src/<name>-<version>`
 * @return `<cache>/registry/<index>/locks/<name>-<version>.lock`
 */
std::filesystem::path registry_lock_file(const std::filesystem::path& unpacked);

/// Records that cx used a cache entry during this run.
void touch(const std::filesystem::path& entry);

/// Writes the recorded uses to `<cache>/last-use.toml`. Nothing to do if none were.
Result<void> flush();

/// The entries in `cache`, with their sizes and last uses, sorted by key.
/// `pinned_tools` are the tool directories cx currently pins (others are superseded).
Result<std::vector<Entry>> scan(const std::filesystem::path& cache, const std::set<std::string>& pinned_tools);

/// Entries a project's lockfile needs, which `gc` never removes.
struct Keep {
    std::set<std::string> registry; // "<name>-<version>"
    std::set<std::string> git;      // "db/<repo>" and "checkouts/<repo>/<commit>"
    /** Patched sources: "<name>-<version>" of locked packages with patches. */
    std::set<std::string> patched = {};
};
Keep keep_for(const Lockfile& lock);

struct GcOptions {
    std::optional<std::int64_t> max_age = std::nullopt;   // seconds; default 90 days (unless max_size alone)
    std::optional<std::uintmax_t> max_size = std::nullopt; // bytes, for the selected kinds together
    std::vector<Kind> kinds = {};                          // empty: every kind but `index`
    std::int64_t now = 0;
};

/// What `cx cache gc` removes: entries older than `max_age` (and superseded tools),
/// then the least recently used ones until the rest fit in `max_size`. Never an
/// entry that `keep` names.
std::vector<const Entry*> select(const std::vector<Entry>& entries, const GcOptions& options, const Keep& keep);

/// "90d", "12h", "2w", "30m", "45s" -> seconds.
Result<std::int64_t> parse_age(std::string_view text);
/// "10GiB", "500MB", "1G", "4096" -> bytes.
Result<std::uintmax_t> parse_size(std::string_view text);
/// 1536 -> "1.5 KiB".
std::string format_size(std::uintmax_t bytes);

/// Removes entries; returns the bytes freed.
Result<std::uintmax_t> remove_entries(const std::vector<const Entry*>& entries);

/// What the lockfile of the project around the current directory needs (empty outside one).
Keep current_project_keep();

/// Seconds since the epoch.
std::int64_t now();

/// `cache.auto-gc` (or `CX_CACHE_AUTO_GC`): runs the age-based cleanup with that age,
/// at most once a day, never offline. Called after a successful command.
void auto_gc();

/// The age `cache.auto-gc` sets, if any.
std::optional<std::string> auto_gc_setting();

} // namespace cx::cache
