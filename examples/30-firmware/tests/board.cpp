#include <bsp/board.hpp>
#include <bsp/test.hpp>

namespace {

int initialized = 42;
int zeroed;

struct Constructed {
    int value;
    Constructed() : value{initialized + 1} {}
};
Constructed constructed;

} // namespace

TEST_CASE("the start-up code prepares memory") {
    CHECK(initialized == 42);
    CHECK(zeroed == 0);
    CHECK(constructed.value == 43);
}

TEST_CASE("the LED counts its toggles") {
    const int before = bsp::led_toggles();
    bsp::led_toggle();
    CHECK(bsp::led_toggles() == before + 1);
}
