#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace tempconv {

enum class Scale { Celsius, Fahrenheit, Kelvin };

struct Temperature {
    double value;
    Scale scale;
};

/// Parses "100C", "-40F" or "300K".
std::optional<Temperature> parse(std::string_view text);

/// `t` in the scale `to`.
Temperature convert(Temperature t, Scale to);

/// "212.0F": rounded to TEMPCONV_DECIMALS decimals.
std::string format(Temperature t);

} // namespace tempconv
