import shapes;

#include <cstdio>

int main() {
    constexpr shapes::Rect r{.width = 6, .height = 7};
    std::printf("area %d, perimeter %d\n", shapes::area(r), shapes::perimeter(r));
}
