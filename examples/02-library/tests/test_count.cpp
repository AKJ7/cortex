// Each file in tests/ is one test program: it passes when it returns 0.
#include <textstats/textstats.hpp>

#include <cstdlib>
#include <print>

int main() {
    const auto stats = textstats::count("one two\nthree\n");
    if (stats != textstats::Stats{.lines = 2, .words = 3, .chars = 14}) {
        std::println(stderr, "got {} lines, {} words, {} chars", stats.lines, stats.words, stats.chars);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
