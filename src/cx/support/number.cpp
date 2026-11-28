#include "cx/support/number.hpp"

#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <version>

namespace cx::number {
namespace {

/// An optional `-`, then a digit or `.`, then only digits, `.`, exponent letters and signs:
/// the texts both implementations agree on (from_chars would take `inf`/`nan`, strtod also
/// whitespace, `+` and hex). The parse itself rejects what is still malformed (`1e`, `1..2`).
bool looks_decimal(std::string_view text) {
    const std::string_view unsigned_part = !text.empty() && text.front() == '-' ? text.substr(1) : text;
    const auto starts_number = [](char c) { return (c >= '0' && c <= '9') || c == '.'; };
    return !unsigned_part.empty() && starts_number(unsigned_part.front()) &&
           unsigned_part.find_first_not_of("0123456789.eE+-") == std::string_view::npos;
}

} // namespace

std::optional<double> parse_double(std::string_view text) {
    if (!looks_decimal(text)) {
        return std::nullopt;
    }
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
    double value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
#else
    // Apple's libc++ (as of Xcode 16) has no floating-point std::from_chars.
    return parse_double_strtod(text);
#endif
}

std::optional<double> parse_double_strtod(std::string_view text) {
    // strtod's decimal point is the C locale's: cx never calls setlocale.
    if (!looks_decimal(text)) {
        return std::nullopt;
    }
    const std::string copy{text};
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(copy.c_str(), &end);
    if (errno == ERANGE || end != copy.c_str() + copy.size()) {
        return std::nullopt;
    }
    return value;
}

} // namespace cx::number
