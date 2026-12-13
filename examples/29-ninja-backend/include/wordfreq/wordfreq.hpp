#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wordfreq {

/// The `top` most frequent words of `text`, most frequent first (ties alphabetically).
std::vector<std::pair<std::string, std::size_t>> most_frequent(std::string_view text, std::size_t top);

} // namespace wordfreq
