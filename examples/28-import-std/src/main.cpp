import std;
import triangle;

int main(int argc, char **argv) {
    const std::vector<std::string_view> words(argv + 1, argv + argc);
    const auto sides = triangle::parse(words);
    if (!sides) {
        std::println(std::cerr, "usage: triangles <a> <b> <c> (the sides of a triangle)");
        return 1;
    }
    std::println("perimeter {}, area {}", triangle::perimeter(*sides), triangle::area(*sides));
    return 0;
}
