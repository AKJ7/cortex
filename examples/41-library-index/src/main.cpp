#include <slug/slug.h>

#include <array>
#include <print>

int main(int argc, char **argv) {
    std::array<char, 256> slug{};
    for (int i = 1; i < argc; ++i) {
        slug_make(argv[i], slug.data(), slug.size());
        std::println("{} (slug {})", slug.data(), SLUG_VERSION);
    }
}
