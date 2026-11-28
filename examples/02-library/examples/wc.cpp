// `cx run --example wc < file`: a tiny `wc` on top of the library.
#include <textstats/textstats.hpp>

#include <iostream>
#include <iterator>
#include <print>
#include <string>

int main() {
    const std::string input{std::istreambuf_iterator<char>{std::cin}, std::istreambuf_iterator<char>{}};
    const auto stats = textstats::count(input);
    std::println("{} {} {}", stats.lines, stats.words, stats.chars);
}
