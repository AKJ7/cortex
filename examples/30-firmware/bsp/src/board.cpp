#include <bsp/board.hpp>

namespace {

volatile int toggles = 0;

} // namespace

namespace bsp {

void led_toggle() {
    toggles = toggles + 1;
}

int led_toggles() {
    return toggles;
}

} // namespace bsp
