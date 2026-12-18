import std;
import triangle;

int main() {
    const std::array<std::string_view, 3> right{"5", "3", "4"};
    const auto sides = triangle::parse(right);
    if (!sides || triangle::area(*sides) != 6.0) {
        std::println(std::cerr, "a 3-4-5 triangle has area 6");
        return 1;
    }
    const std::array<std::string_view, 3> flat{"1", "2", "3"};
    if (triangle::parse(flat)) {
        std::println(std::cerr, "1-2-3 is not a triangle");
        return 1;
    }
    return 0;
}
