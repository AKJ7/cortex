// A libFuzzer target: libFuzzer calls it with generated inputs, looking for crashes and,
// with the `fuzz` profile's sanitizers, memory errors and undefined behavior.
#include <roman/roman.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    const std::string_view text{reinterpret_cast<const char *>(data), size};
    // Whatever parses must be written back the same way.
    if (const auto number = roman::parse(text); number && roman::format(*number) != text) {
        std::abort();
    }
    return 0;
}
