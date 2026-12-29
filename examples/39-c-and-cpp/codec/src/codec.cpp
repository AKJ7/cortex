#include <codec/codec.hpp>

#include "rle.h"

#include <algorithm>
#include <cstddef>
#include <format>

namespace codec {

std::optional<std::string> encode(std::string_view text) {
    if (std::ranges::any_of(text, [](char c) { return std::string_view{"0123456789"}.contains(c); })) { // C++23
        return std::nullopt;
    }
    std::string out;
    while (!text.empty()) {
        const std::size_t run = rle_run(text.data(), text.size());
        out += std::format("{}{}", run, text.front());
        text.remove_prefix(run);
    }
    return out;
}

std::optional<std::string> decode(std::string_view text) {
    std::string out;
    while (!text.empty()) {
        std::size_t count = 0;
        char character = 0;
        const std::size_t used = rle_read(text.data(), text.size(), &count, &character);
        if (used == 0) {
            return std::nullopt;
        }
        out.append(count, character);
        text.remove_prefix(used);
    }
    return out;
}

} // namespace codec
