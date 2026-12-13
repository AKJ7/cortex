#include <checksum/checksum.hpp>

namespace checksum {

std::uint32_t adler32(std::string_view data) {
    constexpr std::uint32_t kMod = 65521;
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const char c : data) {
        a = (a + static_cast<unsigned char>(c)) % kMod;
        b = (b + a) % kMod;
    }
    return (b << 16) | a;
}

std::uint32_t fnv1a(std::string_view data) {
    std::uint32_t hash = 2166136261u;
    for (const char c : data) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619u;
    }
    return hash;
}

} // namespace checksum
