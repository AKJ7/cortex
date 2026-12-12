#pragma once

#include <cstdint>
#include <string_view>

namespace checksum {

/// Adler-32, as zlib computes it.
std::uint32_t adler32(std::string_view data);

/// 32-bit FNV-1a.
std::uint32_t fnv1a(std::string_view data);

} // namespace checksum
