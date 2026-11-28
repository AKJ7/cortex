#include <vecmath/vecmath.hpp>

#include <cstdlib>

int main() {
    const auto sum = vecmath::add({.x = 1, .y = 2}, {.x = 2, .y = 2});
    return vecmath::length(sum) == 5 ? EXIT_SUCCESS : EXIT_FAILURE;
}
