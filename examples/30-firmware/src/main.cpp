#include <bsp/board.hpp>

#if __STDC_HOSTED__
#include <cstdio>
#endif

int main() {
    for (int i = 0; i < 6; ++i) {
        bsp::led_toggle();
    }
#if __STDC_HOSTED__
    std::printf("blinked %d times\n", bsp::led_toggles());
#endif
    return bsp::led_toggles() == 6 ? 0 : 1;
}
