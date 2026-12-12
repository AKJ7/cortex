/**
 * @file main.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The unit tests' runner: runs every `TEST_CASE`, or those a filter picks.
 *
 * It also speaks cx's test-case protocol (roadmap 58), so `cx test` runs each case as
 * its own test: `--cx-list` prints the cases, and a case's exact name runs only it.
 */
#include "test.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <print>
#include <string_view>

namespace cx::test {

std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

std::vector<std::string>& failures() {
    static std::vector<std::string> list;
    return list;
}

} // namespace cx::test

int main(int argc, char** argv) {
    const std::string_view filter = argc > 1 ? argv[1] : "";
    const auto& cases = cx::test::registry();
    // cx's test-case protocol (roadmap 58): `--cx-list` prints one case per line, and a
    // case's exact name runs only that case. Any other argument is a substring filter.
    if (filter == "--cx-list") {
        for (const auto& c : cases) {
            std::println("{}", c.name);
        }
        return 0;
    }
    const bool exact = std::ranges::any_of(cases, [&](const cx::test::Case& c) { return c.name == filter; });
    int failed = 0;
    int ran = 0;
    for (const auto& c : cases) {
        if (exact ? c.name != filter : !filter.empty() && c.name.find(filter) == std::string::npos) {
            continue;
        }
        ++ran;
        auto& failures = cx::test::failures();
        failures.clear();
        // Last-resort guard: cx does not throw, but the standard library might.
        try {
            c.fn();
        } catch (const std::exception& e) {
            failures.push_back(std::format("unexpected exception: {}", e.what()));
        }
        if (failures.empty()) {
            std::println("ok    {}", c.name);
            continue;
        }
        ++failed;
        std::println("FAIL  {}", c.name);
        for (const auto& message : failures) {
            std::println("  {}", message);
        }
    }
    std::println("\n{} passed, {} failed", ran - failed, failed);
    return failed == 0 ? 0 : 1;
}
