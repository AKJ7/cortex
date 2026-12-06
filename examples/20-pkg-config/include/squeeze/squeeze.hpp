#pragma once

#include <zlib.h>

#include <optional>
#include <string>
#include <string_view>

namespace squeeze {

/** zlib's compression level, from Z_NO_COMPRESSION to Z_BEST_COMPRESSION. */
using Level = decltype(Z_BEST_COMPRESSION);

/** Compresses `text` into zlib's format, or nothing if zlib fails. */
std::optional<std::string> compress(std::string_view text, Level level = Z_BEST_COMPRESSION);

/** Restores `original_size` bytes from `data`, or nothing if `data` is invalid. */
std::optional<std::string> decompress(std::string_view data, std::size_t original_size);

} // namespace squeeze
