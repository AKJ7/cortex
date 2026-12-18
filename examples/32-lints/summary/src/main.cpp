#include <stats/stats.hpp>

#include <charconv>
#include <cstddef>
#include <print>
#include <span>
#include <string_view>
#include <vector>

int main(int argc, char *argv[]) {
    std::vector<int> values;
    for (const char *arg : std::span(argv, static_cast<std::size_t>(argc)).subspan(1)) {
        const std::string_view text{arg};
        int value = 0;
        if (std::from_chars(text.data(), text.data() + text.size(), value).ec != std::errc{}) {
            std::println(stderr, "not a number: {}", text);
            return 1;
        }
        values.push_back(value);
    }
    std::println("mean {}, range {}", stats::mean(values), stats::range(values));
    return 0;
}
