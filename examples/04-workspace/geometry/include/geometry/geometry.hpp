#pragma once

namespace geometry {

struct Rect {
    double width = 0;
    double height = 0;
};

double area(Rect r);
double perimeter(Rect r);

} // namespace geometry
