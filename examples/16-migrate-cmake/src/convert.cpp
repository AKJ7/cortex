#include <tempconv/tempconv.hpp>

#include <format>

namespace tempconv {

namespace {

double to_celsius(Temperature t) {
    switch (t.scale) {
    case Scale::Celsius:
        return t.value;
    case Scale::Fahrenheit:
        return (t.value - 32.0) * 5.0 / 9.0;
    case Scale::Kelvin:
        return t.value - 273.15;
    }
    return t.value;
}

char suffix(Scale scale) {
    switch (scale) {
    case Scale::Celsius:
        return 'C';
    case Scale::Fahrenheit:
        return 'F';
    case Scale::Kelvin:
        return 'K';
    }
    return '?';
}

} // namespace

Temperature convert(Temperature t, Scale to) {
    const double c = to_celsius(t);
    switch (to) {
    case Scale::Celsius:
        return {c, to};
    case Scale::Fahrenheit:
        return {c * 9.0 / 5.0 + 32.0, to};
    case Scale::Kelvin:
        return {c + 273.15, to};
    }
    return t;
}

std::string format(Temperature t) {
    return std::format("{:.{}f}{}", t.value, TEMPCONV_DECIMALS, suffix(t.scale));
}

} // namespace tempconv
