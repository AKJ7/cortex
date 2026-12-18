#include <stats/stats.hpp>

#include <array>
#include <cstdlib>

int main() {
    const std::array values{1, 2, 3, 4};
    const bool ok =
        stats::mean(values) > 2.4 && stats::mean(values) < 2.6 && stats::range(values) == 3 && stats::range({}) == 0;
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
