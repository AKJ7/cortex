#include <morse.h>
#include <rot13.h>

#include <array>
#include <print>
#include <string>

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        std::array<char, 512> code{};
        std::array<char, 512> text{};
        morse_encode(argv[i], code.data(), code.size());
        morse_decode(code.data(), text.data(), text.size());
        std::string secret{text.data()};
        rot13(secret.data());
        std::println("{} = {} (rot13: {})", code.data(), text.data(), secret);
    }
}
