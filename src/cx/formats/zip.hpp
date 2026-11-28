#pragma once

// Reading zip archives (and raw deflate streams), for the tools cx downloads:
// Ninja, CMake on Windows and the clang-format/clang-tidy wheels are zip files
// (.tar.gz files are archive.hpp's). Only what those archives use:
// stored and deflated entries, no encryption, no ZIP64, no multi-disk archives.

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
};

/// Like `inflate`, for a deflate stream followed by other data (a gzip trailer): says
/// where the stream ended.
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

/// Unpacks every entry below `dest`, keeping Unix executable bits. Fails for entries
/// whose names would leave `dest` (absolute paths, `..`) and for symbolic links.
Result<void> extract(std::string_view archive, const std::filesystem::path& dest);

} // namespace cx::zip
