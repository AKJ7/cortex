#include <vecmath/vecmath.hpp>

#include <print>

int main() {
    const vecmath::Vec2 v{.x = 3, .y = 4};
    std::println("|({}, {})| = {}", v.x, v.y, vecmath::length(v));
}
