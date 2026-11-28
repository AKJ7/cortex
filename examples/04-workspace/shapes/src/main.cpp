#include <geometry/geometry.hpp>

#include <cstdlib>
#include <print>

int main(int argc, char **argv) {
    if (argc != 3) {
        std::println(stderr, "usage: shapes <width> <height>");
        return EXIT_FAILURE;
    }
    const geometry::Rect r{.width = std::atof(argv[1]), .height = std::atof(argv[2])};
    std::println("area {}, perimeter {}", geometry::area(r), geometry::perimeter(r));
}
