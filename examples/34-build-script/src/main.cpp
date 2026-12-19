#include <convert/convert.hpp>
#include <convert_build.h>

#include <cstdlib>
#include <print>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view{argv[1]} == "--list") {
        std::println("{} units, table built for {}:", CONVERT_UNIT_COUNT, CONVERT_BUILT_FOR);
        for (const auto &unit : convert::units()) {
            std::println("  {:<6} {} m", unit.name, unit.meters);
        }
        return EXIT_SUCCESS;
    }
    if (argc != 4) {
        std::println(stderr, "usage: convert VALUE FROM TO, or convert --list");
        return EXIT_FAILURE;
    }
    const double value = std::stod(argv[1]);
    const auto result = convert::length(value, argv[2], argv[3]);
    if (!result) {
        std::println(stderr, "unknown unit (see --list)");
        return EXIT_FAILURE;
    }
    std::println("{} {} = {:.3f} {}", value, argv[2], *result, argv[3]);
    return EXIT_SUCCESS;
}
