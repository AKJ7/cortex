#include <convert/convert.hpp>
#include <convert_build.h>

#include <cmath>
#include <cstdlib>
#include <print>

int main() {
    const auto km = convert::length(1, "mi", "km");
    if (!km || std::abs(*km - 1.609344) > 1e-9) {
        std::println(stderr, "1 mi should be 1.609344 km");
        return EXIT_FAILURE;
    }
    if (convert::length(1, "parsec", "m")) {
        std::println(stderr, "parsec isn't in the table");
        return EXIT_FAILURE;
    }
    if (convert::units().size() != CONVERT_UNIT_COUNT) {
        std::println(stderr, "the table and the generated header disagree");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
