#!/usr/bin/env -S cx run --script
// A single-file program: the manifest is in the comment block below, so this one file is
// all there is (plus the library it uses, next to it). Run it with
//
//   cx run top-words.cpp -- 3 < ../README.md    # the 3 most common words of a file
//   chmod +x top-words.cpp && ./top-words.cpp 3 < ../README.md
//   cx add fmt --script top-words.cpp            # edits the block below
//   cx update --script top-words.cpp             # writes top-words.cpp.lock
//
// It builds in cx's cache, not here; diagnostics still point at this file's lines.
//
// /// cx
// [package]
// standard = 23
//
// [dependencies]
// wordtools = { path = "wordtools" }   # relative to this file
// ///

#include <wordtools/wordtools.hpp>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

int main(int argc, char **argv) {
    const std::size_t top = argc > 1 ? std::strtoul(argv[1], nullptr, 10) : 5;
    std::map<std::string, int> counts;
    for (std::string line; std::getline(std::cin, line);) {
        for (const auto &word : wordtools::words(line)) {
            ++counts[word];
        }
    }
    std::vector<std::pair<std::string, int>> sorted(counts.begin(), counts.end());
    std::ranges::stable_sort(sorted, [](const auto &a, const auto &b) { return a.second > b.second; });
    for (const auto &[word, count] : sorted | std::views::take(top)) {
        std::println("{:>4} {}", count, word);
    }
}
