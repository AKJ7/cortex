#include <tempconv/tempconv.hpp>

#include <cstdlib>
#include <string>

namespace tempconv {

std::optional<Temperature> parse(std::string_view text) {
    if (text.size() < 2) {
        return std::nullopt;
    }
    Scale scale{};
    switch (text.back()) {
    case 'C':
        scale = Scale::Celsius;
        break;
    case 'F':
        scale = Scale::Fahrenheit;
        break;
    case 'K':
        scale = Scale::Kelvin;
        break;
    default:
        return std::nullopt;
    }
    // std::strtod rather than std::from_chars: Apple's libc++ has no floating-point
    // from_chars yet.
    const std::string number{text.substr(0, text.size() - 1)};
    char *end = nullptr;
    const double value = std::strtod(number.c_str(), &end);
    if (number.empty() || end != number.c_str() + number.size()) {
        return std::nullopt;
    }
    return Temperature{value, scale};
}

} // namespace tempconv
