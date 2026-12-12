#include <xxhash.h>
#include <zlib.h>

#include <iostream>
#include <iterator>
#include <print>
#include <string>
#include <vector>

int main() {
    const std::string input{std::istreambuf_iterator<char>{std::cin}, {}};
    uLongf size = compressBound(static_cast<uLong>(input.size()));
    std::vector<Bytef> compressed(size);
    if (compress(compressed.data(), &size, reinterpret_cast<const Bytef *>(input.data()),
                 static_cast<uLong>(input.size())) != Z_OK) {
        std::println(stderr, "compression failed");
        return 1;
    }
    const auto hash = XXH64(input.data(), input.size(), 0);
    std::println("{} bytes -> {} bytes compressed, xxh64 {:016x}", input.size(), size, hash);
}
