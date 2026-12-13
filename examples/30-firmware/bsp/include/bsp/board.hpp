#pragma once

namespace bsp {

/// Toggles the board's LED (here: counts the toggles, so the program is testable on QEMU).
void led_toggle();

/// How often the LED was toggled.
int led_toggles();

} // namespace bsp
