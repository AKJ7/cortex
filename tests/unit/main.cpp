#include "test.hpp"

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
    int failed = 0;
    int ran = 0;
    for (const auto& c : cx::test::registry()) {
        if (!filter.empty() && c.name.find(filter) == std::string::npos) {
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
