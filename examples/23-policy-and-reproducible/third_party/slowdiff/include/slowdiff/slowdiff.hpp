#pragma once

#include <cstddef>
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
    // Newlines and quotes escaped by hand: GCC 14's library has no `{:?}` for strings.
    const auto quoted = [](std::string_view text) {
        std::string out = "\"";
        for (const char c : text) {
            if (c == '\n') {
                out += "\\n";
            } else {
                if (c == '"' || c == '\\') {
                    out += '\\';
                }
                out += c;
            }
        }
        return out + '"';
    };
    return std::format("texts differ at byte {}:\n  want: {}\n  got:  {}\n", i, quoted(want.substr(i)),
                       quoted(got.substr(i)));
}

} // namespace slowdiff
