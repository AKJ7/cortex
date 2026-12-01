/**
 * @file xz.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief A streaming xz (LZMA2) decoder, for the `.tar.xz` compiler releases cx downloads.
 */
#pragma once

// What the LLVM release archives (and `xz`'s defaults) use: one or more concatenated
// streams with any number of blocks, the LZMA2 filter alone, and None, CRC32, CRC64 or
// SHA-256 checks. BCJ and delta filters are refused with a clear error. The decoder pulls
// its input from a `Source` and pushes the output to a `Sink` in pieces, so archives of
// several gigabytes never are in memory at once; memory use is the dictionary (8 MiB for
// `xz -6`, 64 MiB for `xz -9`) plus a chunk.

#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace cx::xz {

/** Returns the next compressed bytes (valid until the next call), or an empty view at the end. */
using Source = std::function<Result<std::string_view>()>;
/** Receives the decompressed bytes in order; a failure stops decoding. */
using Sink = std::function<Result<void>(std::string_view)>;

/**
 * @brief Limits on what a decoder may use.
 */
struct Options {
    /** The most bytes the output may have (against decompression bombs). */
    std::uint64_t limit = UINT64_MAX;
    /** The largest LZMA2 dictionary the decoder allocates. */
    std::uint64_t max_dictionary = std::uint64_t{1} << 30;
};

/**
 * @brief Whether `data` starts with the xz magic bytes.
 *
 * @param data The first bytes of a file
 * @return True for xz data
 */
bool is_xz(std::string_view data);

/**
 * @brief Decodes xz data from `source` into `sink`, checking every block's check and the index.
 *
 * @param source Where the compressed bytes come from
 * @param sink Where the decompressed bytes go
 * @param options Output and memory limits
 * @return Nothing, or an error for invalid, damaged, truncated or unsupported data, a limit that
 *         was exceeded, or an error from `source` or `sink`
 */
Result<void> decode(const Source& source, const Sink& sink, const Options& options = {});

/**
 * @brief Decodes xz data held in memory.
 *
 * @param data The compressed bytes
 * @param limit The most bytes the output may have
 * @return The decompressed bytes, or an error as for `decode`
 */
Result<std::string> decompress(std::string_view data, std::uint64_t limit = UINT64_MAX);

/**
 * @brief CRC-64 (ECMA-182, as xz uses it) of `data`, continuing from `crc`.
 *
 * @param data The bytes to add
 * @param crc The CRC of the bytes before, or 0
 * @return The CRC of everything so far
 */
std::uint64_t crc64(std::string_view data, std::uint64_t crc = 0);

} // namespace cx::xz
