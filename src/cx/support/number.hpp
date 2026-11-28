#pragma once

// Number parsing that works with every standard library cx supports.

#include <optional>
#include <string_view>

namespace cx::number {

/// Parses all of `text` as a decimal floating-point number ("1.5", "-2e10", ".5"): an
/// optional `-`, then digits, `.` and an exponent. Unlike `std::from_chars`, `inf` and
/// `nan` are refused too. Returns nothing if `text` isn't one, or if it is out of
/// `double`'s range.
std::optional<double> parse_double(std::string_view text);

/// `parse_double` through `std::strtod`, for standard libraries without a floating-point
/// `std::from_chars` (Apple's libc++). Public so the tests check it on every platform.
std::optional<double> parse_double_strtod(std::string_view text);

} // namespace cx::number
