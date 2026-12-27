/**
 * @file archive.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reproducible tar + gzip writing, and .tar.gz/.tar.xz extraction.
 */
#pragma once

// Reproducible .tar.gz writing for `cx package`: entries are sorted,
// every timestamp is 0, owners are 0/0, and there are no extended attributes, so
// the same files always give the same bytes and the same checksum.
//
// And .tar.gz reading, so cx needs no system `tar`: registry packages, artifact-store
// entries, uploads to `cx-registry`, cx releases and the tools cx downloads. And
// .tar.xz reading for managed compilers, streamed, since those archives
// are several gigabytes.

#include "cx/formats/limits.hpp"
#include "cx/formats/xz.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cx::archive {

struct File {
    std::string path; // inside the archive, with `/` separators
    std::string content;
    bool executable = false;
};

/**
 * @brief A POSIX ustar archive of `files`, sorted by path.
 *
 * @param files The files
 * @param mtime Every entry's modification time, in Unix seconds (`SOURCE_DATE_EPOCH` for `cx dist`)
 * @return The archive, or an error for a path ustar can't store
 */
Result<std::string> tar(std::vector<File> files, std::int64_t mtime = 0);

/// Wraps `data` in a gzip member, compressed with deflate.hpp's deterministic encoder.
std::string gzip(std::string_view data);

/// CRC-32 (ISO-HDLC, as used by gzip and zlib).
std::uint32_t crc32(std::string_view data);

/// Decompresses gzip data (RFC 1952), every member of it, checking each member's CRC-32
/// and size. Fails when the output would grow past `limit` bytes.
Result<std::string> gunzip(std::string_view data, std::size_t limit = SIZE_MAX);

/**
 * @brief Decompresses gzip data as the other `gunzip` does, within an archive's limits.
 *
 * @param data The gzip data
 * @param limits Its `max_size` and `max_ratio` count
 * @return The decompressed bytes, or an error for invalid data or one that names the limit
 */
Result<std::string> gunzip(std::string_view data, const Limits& limits);

struct ExtractOptions {
    /// Leading path components to drop, as `tar --strip-components`. Entries with no
    /// more components than that are skipped.
    std::size_t strip_components = 0;
    /// When not empty, only these entries (paths as stored, before stripping) are
    /// unpacked, and each of them must be in the archive.
    std::vector<std::string> only = {};
    /** What unpacking may use (against decompression bombs). */
    Limits limits = {};
    /** When not empty, only paths (after stripping) matching one of these `fs::glob_match` globs are unpacked. */
    std::vector<std::string> keep = {};
};

/**
 * @brief Unpacks a tar archive whose bytes arrive in pieces, as `untar` does for one in memory.
 */
class Untar {
public:
    /**
     * @brief Prepares unpacking below `dest`.
     *
     * @param dest The destination directory
     * @param options What to strip and select
     */
    Untar(std::filesystem::path dest, ExtractOptions options);
    ~Untar();
    Untar(const Untar&) = delete;
    Untar& operator=(const Untar&) = delete;

    /**
     * @brief Unpacks the next bytes of the archive.
     *
     * @param data The bytes after the ones fed before
     * @return Nothing, or an error for an invalid archive or a file that can't be written
     */
    Result<void> feed(std::string_view data);

    /**
     * @brief Finishes after the last bytes: makes the symbolic links and checks `only`.
     *
     * @return Nothing, or an error for an archive that ended early or lacks a wanted entry
     */
    Result<void> finish();

private:
    struct State;
    std::unique_ptr<State> state_;
};

/// Unpacks a tar archive below `dest`: ustar, pax (`path`, `linkpath`, `size`) and
/// GNU (long names, base-256 sizes) entries; files, directories, hard links (copied)
/// and symbolic links. Keeps executable bits, but not owners or timestamps (files get
/// the time they were unpacked, so builds see a changed file as newer). Fails for
/// names that would leave `dest` (absolute, `..`, `\`, `:`) and for symbolic links
/// pointing outside it; links are made last, so no file is written through one, and
/// never below another link.
/// Devices and FIFOs are skipped.
Result<void> untar(std::string_view tar, const std::filesystem::path& dest, const ExtractOptions& options = {});

/// `untar(gunzip(data))`.
Result<void> extract_tar_gz(std::string_view data, const std::filesystem::path& dest,
                            const ExtractOptions& options = {});

/**
 * @brief Unpacks a .tar.xz archive read from `source`, without holding it in memory.
 *
 * @param source Where the compressed bytes come from
 * @param dest The destination directory
 * @param options As for `untar`
 * @return Nothing, or an error for invalid xz or tar data
 */
Result<void> extract_tar_xz(const xz::Source& source, const std::filesystem::path& dest,
                            const ExtractOptions& options = {});

/**
 * @brief Unpacks the .tar.xz file `archive`, reading it in pieces.
 *
 * @param archive The archive on disk
 * @param dest The destination directory
 * @param options As for `untar`
 * @return Nothing, or an error for an unreadable file or invalid data
 */
Result<void> extract_tar_xz_file(const std::filesystem::path& archive, const std::filesystem::path& dest,
                                 const ExtractOptions& options = {});

} // namespace cx::archive
