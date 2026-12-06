/**
 * @file diff.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Unified diffs: reading them and applying them to a directory (roadmap 45).
 *
 * Reads what `git diff` and `diff -u` write: several files, new and deleted files,
 * renames and `\ No newline at end of file`. A hunk applies only where its context
 * matches exactly; it may have moved (an offset), but cx never applies one "with
 * fuzz", which would not be reproducible. Binary patches are refused. No `patch`
 * program is run, so this works the same on Windows.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::diff {

/** @brief One line of a hunk. */
struct Line {
    /** ' ' context, '-' removed, '+' added. */
    char kind = ' ';
    std::string text;
};

/** @brief One `@@ -a,b +c,d @@` block. */
struct Hunk {
    std::size_t old_start = 0;
    std::size_t old_count = 0;
    std::size_t new_start = 0;
    std::size_t new_count = 0;
    std::vector<Line> lines;
    /** The last old (new) line has no newline after it. */
    bool old_no_newline = false;
    bool new_no_newline = false;
    /** Where the hunk starts in the patch file, for messages. */
    std::size_t patch_line = 0;
};

/** @brief The changes to one file. */
struct FilePatch {
    /** The paths as the diff names them; nullopt is `/dev/null` (a new or deleted file). */
    std::optional<std::string> old_path;
    std::optional<std::string> new_path;
    /** From `diff --git`, whose paths start with `a/` and `b/`. */
    bool git = false;
    std::vector<Hunk> hunks;
};

/**
 * @brief Reads a unified diff.
 *
 * Text outside the file sections (a commit message, `index` lines) is skipped.
 *
 * @param text The diff
 * @param source Names the diff in errors
 * @return The file patches in order, or an error for a malformed or binary diff, or one
 *         without any change
 */
Result<std::vector<FilePatch>> parse(std::string_view text, std::string_view source);

/**
 * @brief Applies one file's hunks to its text.
 *
 * @param patch The file's changes
 * @param original The file's text, nullopt when it doesn't exist
 * @param name Names the file in errors
 * @return The new text, nullopt when the patch deletes the file, or an error naming
 *         the hunk and line that don't match
 */
Result<std::optional<std::string>> apply(const FilePatch& patch, const std::optional<std::string>& original,
                                         std::string_view name);

/**
 * @brief The path a file patch changes, relative to the patched directory.
 *
 * `a/` and `b/` are dropped from git paths. Other diffs (`diff -u old/x.c new/x.c`)
 * drop their first directory, unless only the path as written exists below `root`.
 *
 * @param patch The file's changes
 * @param root The directory being patched
 * @return The relative path, or an error for an absolute path or one that leaves `root`
 */
Result<std::string> target_path(const FilePatch& patch, const std::filesystem::path& root);

/**
 * @brief Applies a whole diff to a directory.
 *
 * @param patches The parsed diff
 * @param root The directory to change
 * @param source Names the diff in errors
 * @return Nothing, or the first file or hunk that doesn't apply
 */
Result<void> apply_to(const std::vector<FilePatch>& patches, const std::filesystem::path& root,
                      std::string_view source);

} // namespace cx::diff
