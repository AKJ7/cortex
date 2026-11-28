#pragma once

// Reproducible .tar.gz writing for `cx package` (roadmap 02): entries are sorted,
// every timestamp is 0, owners are 0/0, and there are no extended attributes, so
// the same files always give the same bytes and the same checksum.
//
// And .tar.gz reading, so cx needs no system `tar`: registry packages, artifact-store
// entries, uploads to `cx-registry`, cx releases and the tools cx downloads.

#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cx::archive {

struct File {
    std::string path; // inside the archive, with `/` separators
    std::string content;
    bool executable = false;
};

/// A POSIX ustar archive of `files`, sorted by path. Fails for paths ustar can't store.
Result<std::string> tar(std::vector<File> files);

/// Wraps `data` in a gzip member, compressed with deflate.hpp's deterministic encoder.
std::string gzip(std::string_view data);

/// CRC-32 (ISO-HDLC, as used by gzip and zlib).
std::uint32_t crc32(std::string_view data);

/// Decompresses gzip data (RFC 1952), every member of it, checking each member's CRC-32
/// and size. Fails when the output would grow past `limit` bytes.
Result<std::string> gunzip(std::string_view data, std::size_t limit = SIZE_MAX);

struct ExtractOptions {
    /// Leading path components to drop, as `tar --strip-components`. Entries with no
    /// more components than that are skipped.
    std::size_t strip_components = 0;
    /// When not empty, only these entries (paths as stored, before stripping) are
    /// unpacked, and each of them must be in the archive.
    std::vector<std::string> only = {};
    /// The most bytes the decompressed archive may have (against gzip bombs).
    std::size_t limit = SIZE_MAX;
};

/// Unpacks a tar archive below `dest`: ustar, pax (`path`, `linkpath`, `size`) and
/// GNU (long names, base-256 sizes) entries; files, directories, hard links (copied)
/// and symbolic links. Keeps executable bits, but not owners or timestamps (files get
/// the time they were unpacked, so builds see a changed file as newer). Fails for
/// names that would leave `dest` (absolute, `..`, `\`, `:`) and for symbolic links
/// pointing outside it; links are made last, so no file is written through one.
/// Devices and FIFOs are skipped.
Result<void> untar(std::string_view tar, const std::filesystem::path& dest, const ExtractOptions& options = {});

/// `untar(gunzip(data))`.
Result<void> extract_tar_gz(std::string_view data, const std::filesystem::path& dest,
                            const ExtractOptions& options = {});

} // namespace cx::archive
