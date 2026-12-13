#include <wordfreq/wordfreq.hpp>

#include <charconv>
#include <cstddef>
#include <format>
#include <iostream>
#include <iterator>
#include <print>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
    std::size_t top = 3;
    if (argc > 1) {
        const std::string_view arg{argv[1]};
        std::from_chars(arg.data(), arg.data() + arg.size(), top);
    }
    const std::string text{std::istreambuf_iterator<char>{std::cin}, std::istreambuf_iterator<char>{}};
    std::string line;
    for (const auto &[word, count] : wordfreq::most_frequent(text, top)) {
        line += std::format("{}{}: {}", line.empty() ? "" : ", ", word, count);
    }
    std::println("{}", line);
}
