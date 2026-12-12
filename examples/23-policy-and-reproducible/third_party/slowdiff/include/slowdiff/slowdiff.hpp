#pragma once

#include <format>
#include <string>
#include <string_view>

namespace slowdiff {

/// Describes the first difference between two texts, or returns "" if they are equal.
inline std::string diff(std::string_view want, std::string_view got) {
    std::size_t i = 0;
    while (i < want.size() && i < got.size() && want[i] == got[i]) {
        ++i;
    }
    if (i == want.size() && i == got.size()) {
        return "";
    }
    return std::format("texts differ at byte {}:\n  want: {:?}\n  got:  {:?}\n", i, want.substr(i), got.substr(i));
}

} // namespace slowdiff
