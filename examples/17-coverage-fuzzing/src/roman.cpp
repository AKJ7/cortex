#include <roman/roman.hpp>

#include <array>
#include <utility>

namespace roman {
namespace {

constexpr std::array<std::pair<int, std::string_view>, 13> kSymbols{{{1000, "M"},
                                                                     {900, "CM"},
                                                                     {500, "D"},
                                                                     {400, "CD"},
                                                                     {100, "C"},
                                                                     {90, "XC"},
                                                                     {50, "L"},
                                                                     {40, "XL"},
                                                                     {10, "X"},
                                                                     {9, "IX"},
                                                                     {5, "V"},
                                                                     {4, "IV"},
                                                                     {1, "I"}}};

} // namespace

std::optional<std::string> format(int number) {
    if (number < 1 || number > 3999) {
        return std::nullopt;
    }
    std::string out;
    for (const auto &[value, symbol] : kSymbols) {
        while (number >= value) {
            out += symbol;
            number -= value;
        }
    }
    return out;
}

std::optional<int> parse(std::string_view text) {
    if (text.empty() || text.size() > 15) {
        return std::nullopt;
    }
    int number = 0;
    std::string_view rest = text;
    for (const auto &[value, symbol] : kSymbols) {
        while (rest.starts_with(symbol)) {
            number += value;
            rest.remove_prefix(symbol.size());
        }
    }
    // Only the standard form: what format() writes for the number.
    if (!rest.empty() || format(number) != text) {
        return std::nullopt;
    }
    return number;
}

} // namespace roman
