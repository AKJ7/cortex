/**
 * @file suggest.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Finding what the user probably meant: "did you mean".
 */
#include "cx/support/suggest.hpp"

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <vector>

namespace cx {
namespace {

/// Edit distance in which swapping two neighboring letters ("buidl") is one edit, as
/// are inserting, deleting and replacing one (optimal string alignment).
std::size_t distance(std::string_view a, std::string_view b) {
    std::vector<std::vector<std::size_t>> d(a.size() + 1, std::vector<std::size_t>(b.size() + 1));
    for (std::size_t i = 0; i <= a.size(); ++i) {
        d[i][0] = i;
    }
    std::iota(d[0].begin(), d[0].end(), std::size_t{0});
    for (std::size_t i = 1; i <= a.size(); ++i) {
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
            d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
                d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
            }
        }
    }
    return d[a.size()][b.size()];
}

} // namespace

std::optional<std::string> suggest(std::string_view name, std::span<const std::string> candidates) {
    // Close enough to be a typo: a third of the name, at least one edit, at most three.
    const std::size_t limit = std::clamp<std::size_t>(name.size() / 3, 1, 3);
    std::optional<std::string> best;
    std::size_t best_distance = limit + 1;
    for (const auto& candidate : candidates) {
        const auto d = distance(name, candidate);
        // Of two equally close ones, the one the user may not have finished typing: "c+" is "c++", not "c".
        const auto better = [&](const std::string& other) {
            const bool begins = candidate.starts_with(name);
            return begins != other.starts_with(name) ? begins : candidate < other;
        };
        if (d < best_distance || (d == best_distance && best && better(*best))) {
            best = candidate;
            best_distance = d;
        }
    }
    return best_distance <= limit ? best : std::nullopt;
}

} // namespace cx
