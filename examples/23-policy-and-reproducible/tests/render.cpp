// Compares the rendered table with the expected text; slowdiff shows where they differ.
#include <slowdiff/slowdiff.hpp>
#include <tablefmt/tablefmt.hpp>

#include <cstdio>
#include <cstdlib>
#include <print>

int main() {
    const auto got = tablefmt::render({{"a", "bb"}, {"ccc", "d"}});
    const auto want = "a    bb\nccc  d\n";
    if (got != want) {
        std::print(stderr, "{}", slowdiff::diff(want, got));
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
