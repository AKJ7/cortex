#include <tempconv/tempconv.hpp>

#include <cstdio>

int main() {
    using tempconv::Scale;
    int failures = 0;
    auto check = [&](const char* input, Scale to, const char* expected) {
        const auto t = tempconv::parse(input);
        const std::string got = t ? tempconv::format(tempconv::convert(*t, to)) : "(no parse)";
        if (got != expected) {
            std::fprintf(stderr, "%s: expected %s, got %s\n", input, expected, got.c_str());
            ++failures;
        }
    };
    check("100C", Scale::Fahrenheit, "212.0F");
    check("-40F", Scale::Celsius, "-40.0C");
    check("373.15K", Scale::Celsius, "100.0C");
    check("25C", Scale::Fahrenheit, "77.0F");
    if (tempconv::parse("hot")) {
        std::fprintf(stderr, "`hot` parsed as a temperature\n");
        ++failures;
    }
    return failures == 0 ? 0 : 1;
}
