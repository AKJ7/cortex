/**
 * @file fs.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Filesystem helpers that report failures as cx::Result instead of throwing.
 *
 * Use these (or std::filesystem's std::error_code overloads), never the throwing
 * std::filesystem overloads.
 */
#pragma once

#include "cx/support/error.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cx::fs {

using std::filesystem::path;

Result<std::string> read_file(const path& file);

/// Writes atomically (temporary file + rename), creating parent directories.
Result<void> write_file(const path& file, std::string_view content);

/**
 * @brief Appends to a file (an append-only log), creating it and its directories.
 *
 * Not atomic: use write_file() for anything that is read back as a whole.
 *
 * @param file The file
 * @param content What to add at its end
 * @return Nothing, or an error if it can't be written
 */
Result<void> append_file(const path& file, std::string_view content);

/// Writes the file only if its content differs. Returns true if it was written.
Result<bool> write_if_changed(const path& file, std::string_view content);

bool exists(const path& p) noexcept;
bool is_directory(const path& p) noexcept;
bool is_regular_file(const path& p) noexcept;
/// True for a symbolic link, even a dangling one.
bool is_symlink(const path& p) noexcept;
/// Where a symbolic link points, as stored (possibly relative to the link's directory).
Result<path> read_symlink(const path& link);
/// Creates a symbolic link `link` to the file `target` (stored as given).
Result<void> create_symlink(const path& target, const path& link);

/**
 * @brief Creates a directory and its missing parents.
 *
 * An empty path is the current directory, which exists: `file.parent_path()` of a bare file name
 * (`release.key`) needs no directory.
 *
 * @param dir The directory
 * @return Nothing, or an error when a directory can't be created
 */
Result<void> create_directories(const path& dir);
Result<void> remove_file(const path& file);
/// Moves a file or directory (`to` must not exist, or be a file or empty directory).
Result<void> rename(const path& from, const path& to);
/// Removes `p` recursively; returns the number of entries removed.
Result<std::uintmax_t> remove_all(const path& p);

/**
 * @brief Copies a source tree into `dest`, replacing what was there.
 *
 * `.git/`, a top-level `target/` and cx's `.cx-ok` markers are left out; file
 * permissions are kept, so scripts stay executable.
 *
 * @param source The tree to copy
 * @param dest Where the copy goes (removed first)
 * @return Nothing, or the file that couldn't be copied
 */
Result<void> copy_tree(const path& source, const path& dest);

Result<path> absolute(const path& p);
Result<path> weakly_canonical(const path& p);
Result<path> current_path();
Result<path> relative(const path& p, const path& base);

/// Regular files in `dir` (recursively if requested), sorted. A missing directory yields no files.
Result<std::vector<path>> list_files(const path& dir, bool recursive);

/// Matches a `/`-separated relative path: `*` matches within one component, `**`
/// across components, `?` one character. A pattern without wildcards also matches
/// everything below a directory of that name.
bool glob_match(std::string_view pattern, std::string_view path);

/// Stable 64-bit FNV-1a hash (used for cache directory names and stamps).
std::uint64_t fnv1a(std::string_view data);

/// A file time in seconds since the Unix epoch (system_clock). The standard lets
/// file_clock offer either to_sys() (libstdc++, libc++) or only to_utc() (MSVC), so
/// this picks whichever the library has. Templated so the branch it doesn't take is
/// never instantiated; the utc_clock branch is also behind the C++20 clocks' feature
/// macro, because libc++ has no utc_clock to even name.
template <typename Clock = std::chrono::file_clock>
std::int64_t unix_seconds(std::chrono::time_point<Clock, typename Clock::duration> t) {
    const auto system = [&] {
        if constexpr (requires { Clock::to_sys(t); }) {
            return Clock::to_sys(t);
        } else {
#if __cpp_lib_chrono >= 201907L
            return std::chrono::utc_clock::to_sys(Clock::to_utc(t));
#else
            static_assert(sizeof(Clock) == 0, "file_clock has no to_sys() and the library has no utc_clock");
            return std::chrono::system_clock::time_point{};
#endif
        }
    }();
    return std::chrono::duration_cast<std::chrono::seconds>(system.time_since_epoch()).count();
}

std::string hex(std::uint64_t value);

/// cx's cache directory: $CX_HOME, else (Windows) %LOCALAPPDATA%\cx, else
/// $XDG_CACHE_HOME/cx, else ~/.cache/cx.
Result<path> cache_dir();

} // namespace cx::fs
