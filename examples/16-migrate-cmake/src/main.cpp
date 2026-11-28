#include <tempconv/tempconv.hpp>
#include <textpad/textpad.hpp>

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    using tempconv::Scale;
    for (int i = 1; i < argc; ++i) {
        const auto t = tempconv::parse(argv[i]);
        if (!t) {
            std::fprintf(stderr, "tempconv: `%s` is not a temperature like 100C, -40F or 300K\n", argv[i]);
            return 1;
        }
        std::string line;
        for (const Scale to : {Scale::Celsius, Scale::Fahrenheit, Scale::Kelvin}) {
            line += textpad::right(tempconv::format(tempconv::convert(*t, to)), 9);
        }
        std::puts(line.c_str());
    }
    return 0;
}
