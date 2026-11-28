#pragma once

#include <cstddef>
#include <string_view>

namespace textstats {

struct Stats {
    std::size_t lines = 0;
    std::size_t words = 0;
    std::size_t chars = 0;

    bool operator==(const Stats &) const = default;
};

/// Counts like `wc`: lines are newline characters, words are runs of non-space characters.
Stats count(std::string_view text);

} // namespace textstats
