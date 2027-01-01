/**
 * @file lockfile.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx.lock`: what a resolution used (written as version 2, or 3 with revisions; version 1 still read).
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx {

/// One resolved package in cx.lock.
struct LockedPackage {
    std::string name;
    std::string version; // empty only in migrated v1 lockfiles
    /** The index entry's revision of that version: 1 unless the entry was repaired. */
    int revision = 1;
    std::string source;  // "registry+<url>", "git+<url>?tag=...", or "path+<relative path>"
    std::optional<std::string> commit = std::nullopt;   // git
    std::optional<std::string> checksum = std::nullopt; // registry: "sha256:<hex>"
    std::vector<std::string> dependencies = {};         // names of the packages it depends on (sorted)
    /** `[patch.<name>] files` of the root: "sha256:<hex>" of each diff, in the order they apply. */
    std::vector<std::string> patches = {};

    bool operator==(const LockedPackage&) const = default;
};

struct Lockfile {
    static constexpr int kVersion = 2;
    /** Written only when a package has a later revision, which a cx that can't read it would silently ignore. */
    static constexpr int kRevisionVersion = 3;

    std::vector<LockedPackage> packages;

    [[nodiscard]] const LockedPackage* find(std::string_view name, std::string_view source) const;
    [[nodiscard]] const LockedPackage* find(std::string_view name) const;

    bool operator==(const Lockfile&) const = default;
};

/// Loads cx.lock (version 1 to 3); returns an empty lockfile if it does not exist.
/// A file with merge-conflict markers fails with a message that names `cx lock`.
Result<Lockfile> load_lockfile(const std::filesystem::path& path);

/**
 * @brief Parses the text of a lockfile (version 1 to 3).
 *
 * @param text The contents of a `cx.lock` without conflict markers
 * @return The lockfile, or an error if the text is not a valid lockfile
 */
Result<Lockfile> parse_lockfile_text(std::string_view text);

/**
 * @brief The sides of a `cx.lock` with git merge-conflict markers.
 *
 * Lines outside the markers belong to every side. `base` is only set for
 * diff3-style conflicts (`|||||||` sections).
 */
struct ConflictedLockfile {
    Lockfile ours;
    Lockfile theirs;
    std::optional<Lockfile> base = std::nullopt;
};

/**
 * @brief Tells whether `text` contains git merge-conflict markers.
 *
 * @param text The contents of a lockfile
 * @return True if a line starts with `<<<<<<<`
 */
bool has_conflict_markers(std::string_view text);

/**
 * @brief Tells whether a lockfile's contents equal what cx would write, apart from line endings.
 *
 * Git checks text files out with CRLF line endings where `core.autocrlf` is on (as on GitHub's Windows
 * runners), so a current `cx.lock` may differ from cx's output only in its `\r` characters.
 *
 * @param file The contents of the lockfile on disk
 * @param serialized What `serialize_lockfile` writes, with LF line endings
 * @return True if the two are equal once every CRLF in `file` is read as LF
 */
bool same_lockfile_text(std::string_view file, std::string_view serialized);

/**
 * @brief Splits a conflicted lockfile into its sides and parses each one.
 *
 * @param text The contents of a `cx.lock` with `<<<<<<<`, `=======` and `>>>>>>>` markers (and
 *        optionally `|||||||` for the merge base)
 * @return The parsed sides, or an error if the markers are unbalanced or a side is not a valid lockfile
 */
Result<ConflictedLockfile> parse_conflicted_lockfile(std::string_view text);

/** @brief Which side of a lockfile merge a package's entry came from. */
enum class MergeSide { Both, Ours, Theirs };

/** @brief The result of merging two lockfiles entry by entry. */
struct LockMerge {
    /** One entry per package: the side that wins is tried first by the solver. */
    Lockfile merged;
    /** The losing side's version of each package whose sides differ, tried second. */
    std::vector<LockedPackage> alternatives;
    /** Where each package's entry in `merged` came from, by name. */
    std::map<std::string, MergeSide, std::less<>> sides;
    /** Packages both sides changed to different git commits, which no rule can order. */
    std::vector<std::string> conflicts;
};

/**
 * @brief Merges two lockfiles (and their base, if known) entry by entry.
 *
 * A package on one side only is kept. When the sides differ, a side that changed the
 * package since `base` wins over one that didn't; otherwise the newer version wins, so a
 * merge never downgrades a package that one side updated. Git packages at different
 * commits that both sides changed are listed in `conflicts`; ours wins in `merged`.
 *
 * @param ours The lockfile of the branch being merged into
 * @param theirs The lockfile of the branch being merged
 * @param base The lockfile of their common ancestor, if known
 * @return The merged lockfile with the losing sides' versions as alternatives
 */
LockMerge merge_lockfiles(const Lockfile& ours, const Lockfile& theirs, const std::optional<Lockfile>& base);

/// Serializes a lockfile as version 2, or 3 if a package has a later revision (packages sorted by name).
std::string serialize_lockfile(const Lockfile& lockfile);

Result<void> save_lockfile(const std::filesystem::path& path, const Lockfile& lockfile);

} // namespace cx
