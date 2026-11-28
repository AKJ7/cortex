#include <geometry/geometry.hpp>

#include <cstdlib>

int main() {
    const geometry::Rect r{.width = 3, .height = 4};
    return geometry::area(r) == 12 && geometry::perimeter(r) == 14 ? EXIT_SUCCESS : EXIT_FAILURE;
}
