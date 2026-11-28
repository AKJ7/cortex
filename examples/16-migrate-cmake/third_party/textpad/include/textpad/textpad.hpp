#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace textpad {

/// `text` padded with spaces on the left to `width` characters.
std::string right(std::string_view text, std::size_t width);

} // namespace textpad
