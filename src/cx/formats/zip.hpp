#pragma once

// Reading zip archives (and raw deflate streams), for the tools cx downloads:
// Ninja, CMake on Windows and the clang-format/clang-tidy wheels are zip files
// (.tar.gz files are archive.hpp's). Only what those archives use:
// stored and deflated entries, no encryption, no ZIP64, no multi-disk archives.

#include "cx/formats/limits.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cx::zip {

/// Decompresses a raw deflate stream (RFC 1951). Fails for invalid data, for data
/// that ends early, and when the output would grow past `limit` bytes.
Result<std::string> inflate(std::string_view data, std::size_t limit = SIZE_MAX);

struct Inflated {
    std::string data;
    std::size_t consumed = 0; // bytes of the input the deflate stream used
    /** The output reached `limit` before the stream ended; `data` is what fit. */
    bool exceeded = false;
};

/// Like `inflate`, for a deflate stream followed by other data (a gzip trailer): says
/// where the stream ended. Output past `limit` is no error here, but sets `exceeded`.
Result<Inflated> inflate_prefix(std::string_view data, std::size_t limit = SIZE_MAX);

struct Entry {
    std::string name;    // `/`-separated, as stored; directories end with `/`
    std::uint16_t method = 0; // 0 = stored, 8 = deflated
    std::uint32_t crc = 0;
    std::uint64_t compressed_size = 0;
    std::uint64_t size = 0;
    std::uint64_t data_offset = 0; // of the entry's data in the archive
    std::uint32_t mode = 0;        // Unix mode bits, 0 when the archive was made elsewhere

    [[nodiscard]] bool is_directory() const { return name.ends_with('/'); }
};

/// The entries of a zip archive, in central directory order.
Result<std::vector<Entry>> entries(std::string_view archive);

/// An entry's contents, decompressed and checked against its CRC-32.
Result<std::string> read(std::string_view archive, const Entry& entry);

/** @brief A file to write into a zip archive. */
struct File {
    /** Inside the archive, with `/` separators. */
    std::string path;
    std::string content;
    bool executable = false;
};

/**
 * @brief A reproducible zip archive of `files`, sorted by path.
 *
 * Entries are deflated with cx's own encoder (stored when that isn't smaller), carry Unix
 * modes (0755 or 0644) and one modification time, and the archive has no extra fields or
 * comments, so the same files always give the same bytes. No ZIP64: each file and the
 * archive must stay below 4 GiB.
 *
 * @param files The files
 * @param mtime Every entry's modification time, in Unix seconds (before 1980 counts as 1980-01-01)
 * @return The archive, or an error for an invalid path or a too large archive
 */
Result<std::string> write(std::vector<File> files, std::int64_t mtime = 0);

/// Unpacks every entry below `dest`, keeping Unix executable bits. Fails for entries
/// whose names would leave `dest` (absolute paths, `..`), for symbolic links, and past `limits`,
/// which are checked before anything is unpacked.
Result<void> extract(std::string_view archive, const std::filesystem::path& dest, const archive::Limits& limits = {});

} // namespace cx::zip
