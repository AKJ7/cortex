#include <logfmt/logfmt.hpp>

#include <print>
#include <string>

int main(int argc, char **argv) {
    const std::string level = argc > 1 ? argv[1] : "info";
    std::string message;
    for (int i = 2; i < argc; ++i) {
        message += (i == 2 ? "" : " ") + std::string{argv[i]};
    }
    std::println("{}", logfmt::line(level, message));
}
