#include <vecmath/vecmath.hpp>

#include <cmath>

namespace vecmath {

double length(Vec2 v) {
    return std::hypot(v.x, v.y);
}

Vec2 add(Vec2 a, Vec2 b) {
    return {.x = a.x + b.x, .y = a.y + b.y};
}

} // namespace vecmath
