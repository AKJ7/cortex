#include <geometry/geometry.hpp>

namespace geometry {

double area(Rect r) {
    return r.width * r.height;
}

double perimeter(Rect r) {
    return 2 * (r.width + r.height);
}

} // namespace geometry
