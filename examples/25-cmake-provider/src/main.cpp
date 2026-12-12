#include <textutil/textutil.hpp>

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <iterator>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

int main() {
    const std::string text{std::istreambuf_iterator<char>{std::cin}, {}};
    std::map<std::string, std::size_t> counts;
    for (auto &word : textutil::words(text)) {
        ++counts[std::move(word)];
    }
    std::vector<std::pair<std::string, std::size_t>> sorted(counts.begin(), counts.end());
    std::ranges::stable_sort(sorted, [](const auto &a, const auto &b) { return a.second > b.second; });
    for (const auto &[word, count] : sorted | std::views::take(3)) {
        std::println("{:4} {}", count, word);
    }
}
