#include <squeeze/squeeze.hpp>

#include <print>
#include <string>

int main() {
    const std::string text(1000, 'x');
    const auto packed = squeeze::compress(text);
    const auto unpacked = packed ? squeeze::decompress(*packed, text.size()) : std::nullopt;
    if (!unpacked || *unpacked != text) {
        std::println(stderr, "zlib failed");
        return 1;
    }
    std::println("zlib {}: {} bytes -> {} bytes -> {} bytes", zlibVersion(), text.size(), packed->size(),
                 unpacked->size());
}
