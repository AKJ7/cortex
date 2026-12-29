#include <roman/roman.hpp>

#ifdef _WIN32
#include <utf8console/utf8console.hpp>
#endif

#include <cstdlib>
#include <print>

int main(int argc, char **argv) {
#ifdef _WIN32
    utf8console::enable();
#endif
    for (int i = 1; i < argc; ++i) {
        const int number = std::atoi(argv[i]);
        std::println("{} = {}", number, roman::numeral(number));
    }
}
