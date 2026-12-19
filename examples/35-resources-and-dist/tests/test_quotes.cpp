#include "quotes.hpp"

#include <quotes/resources.hpp>

#include <cstdlib>
#include <print>

int main() {
    // tests/fixture.txt was copied next to this test program.
    const auto line = first_line(quotes::resource_dir() / "fixture.txt");
    if (line != "first line of the fixture") {
        std::println(stderr, "the fixture isn't next to the test");
        return EXIT_FAILURE;
    }
    if (first_line(quotes::resource_dir() / "missing.txt")) {
        std::println(stderr, "a missing file can't have a first line");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
