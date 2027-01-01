#include <durations/durations.hpp>

#include <charconv>
#include <cstddef>
#include <system_error>

namespace durations {

std::optional<std::chrono::seconds> parse(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::chrono::seconds total{0};
    while (!text.empty()) {
        int value = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{} || value < 0) {
            return std::nullopt;
        }
        text.remove_prefix(static_cast<std::size_t>(end - text.data()));
        if (text.starts_with('h')) {
            total += std::chrono::hours{value};
        } else if (text.starts_with('m')) {
            total += std::chrono::minutes{value};
        } else if (text.starts_with('s')) {
            total += std::chrono::seconds{value};
        } else {
            return std::nullopt;
        }
        text.remove_prefix(1);
    }
    return total;
}

} // namespace durations
