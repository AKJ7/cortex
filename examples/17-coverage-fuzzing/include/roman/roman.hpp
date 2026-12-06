#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace roman {

/// Writes 1..3999 as a Roman numeral ("MCMXCIX"); other numbers have none.
std::optional<std::string> format(int number);

/// Reads a Roman numeral in its standard form; anything else (including "IIII") is nullopt.
std::optional<int> parse(std::string_view text);

} // namespace roman
