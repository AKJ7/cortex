#include <palette/palette.h>

#include <charconv>
#include <print>
#include <string_view>

int main(int argc, char **argv) {
    unsigned count = 3;
    if (argc > 1) {
        const std::string_view text{argv[1]};
        std::from_chars(text.data(), text.data() + text.size(), count);
    }
    for (unsigned i = 0; i < count; ++i) {
        std::println("#{:06x}", palette_color(i, count));
    }
}
