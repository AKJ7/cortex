// Compresses a buffer with zlib and reports the result with fmt, both from vcpkg.
#include <fmt/format.h>
#include <zlib.h>

#include <string>
#include <vector>

int main() {
    const std::string input(1000, 'x');
    uLongf size = compressBound(static_cast<uLong>(input.size()));
    std::vector<Bytef> output(size);
    if (compress(output.data(), &size, reinterpret_cast<const Bytef *>(input.data()),
                 static_cast<uLong>(input.size())) != Z_OK) {
        fmt::print(stderr, "compress failed\n");
        return 1;
    }
    fmt::print("{} bytes -> {} bytes with zlib {}\n", input.size(), size, zlibVersion());
}
