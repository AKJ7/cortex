#pragma once

// Only C++17 here: see `interface-standard` in cx.toml.
#include <optional>
#include <string>
#include <string_view>

namespace codec {

/// Run-length encodes `text` ("aaab" becomes "3a1b"); nothing if it contains digits.
std::optional<std::string> encode(std::string_view text);

/// The text that encode() was given; nothing if `text` isn't encoded text.
std::optional<std::string> decode(std::string_view text);

} // namespace codec
