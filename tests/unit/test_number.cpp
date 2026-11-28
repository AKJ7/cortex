#include "test.hpp"

#include "cx/support/number.hpp"

#include <optional>
#include <string_view>

using namespace cx;

namespace {

// Both implementations: std::from_chars where the library has it, and the strtod fallback
// that Apple's libc++ uses, which must accept and reject exactly the same texts.
void check_both(std::string_view text, std::optional<double> expected) {
    for (const auto parse : {number::parse_double, number::parse_double_strtod}) {
        const auto got = parse(text);
        CHECK_EQ(got.has_value(), expected.has_value());
        if (got && expected) {
            CHECK_EQ(*got, *expected);
        }
    }
}

} // namespace

TEST_CASE("number: parse_double accepts decimal floats") {
    check_both("0", 0.0);
    check_both("1.5", 1.5);
    check_both("-2.25", -2.25);
    check_both(".5", 0.5);
    check_both("3.", 3.0);
    check_both("1e3", 1000.0);
    check_both("-4.5E-1", -0.45);
    check_both("2e+2", 200.0);
}

TEST_CASE("number: parse_double rejects everything else, inf and nan included") {
    for (std::string_view text :
         {"", "-", "+1", " 1", "1 ", "1.5x", "0x1p3", "inf", "-inf", "nan", "--1", "e5", "1e", "1..2", "1e400", "1e-400"}) {
        check_both(text, std::nullopt);
    }
}
