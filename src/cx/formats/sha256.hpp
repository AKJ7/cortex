#pragma once

#include <string>
#include <string_view>

namespace cx {

/// SHA-256 of `data` as 64 lowercase hex characters (FIPS 180-4).
std::string sha256_hex(std::string_view data);

} // namespace cx
