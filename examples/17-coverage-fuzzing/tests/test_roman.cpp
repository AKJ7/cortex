#include <roman/roman.hpp>

#include <cstdlib>
#include <print>

int main() {
    for (const int n : {1, 4, 9, 14, 40, 90, 400, 1999, 2026, 3999}) {
        const auto text = roman::format(n);
        if (!text || roman::parse(*text) != n) {
            std::println(stderr, "{} did not round-trip", n);
            return EXIT_FAILURE;
        }
    }
    return EXIT_SUCCESS;
}
