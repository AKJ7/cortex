#include <textstats/textstats.hpp>

#include <cstdlib>

int main() {
    return textstats::count("") == textstats::Stats{} ? EXIT_SUCCESS : EXIT_FAILURE;
}
