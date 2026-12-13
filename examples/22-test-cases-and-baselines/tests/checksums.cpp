// One test program, several cases. With `[test] framework = "cx"`, cx runs `checksums --cx-list`
// to learn the cases and `checksums <case>` to run one, so each case is a test of its own.
#include <checksum/checksum.hpp>

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <print>
#include <string_view>
#include <utility>

namespace {

bool expect(std::uint32_t got, std::uint32_t want) {
    if (got != want) {
        std::println(stderr, "got {:#010x}, expected {:#010x}", got, want);
    }
    return got == want;
}

const std::pair<std::string_view, std::function<bool()>> kCases[] = {
    {"adler32/empty", [] { return expect(checksum::adler32(""), 0x00000001); }},
    {"adler32/wikipedia", [] { return expect(checksum::adler32("Wikipedia"), 0x11e60398); }},
    {"fnv1a/empty", [] { return expect(checksum::fnv1a(""), 0x811c9dc5); }},
    {"fnv1a/abc", [] { return expect(checksum::fnv1a("abc"), 0x1a47e90b); }},
};

} // namespace

int main(int argc, char **argv) {
    const std::string_view arg = argc > 1 ? argv[1] : "";
    if (arg == "--cx-list") {
        for (const auto &[name, _] : kCases) {
            std::println("{}", name);
        }
        return EXIT_SUCCESS;
    }
    bool ok = true;
    bool ran = false;
    for (const auto &[name, run] : kCases) {
        if (arg.empty() || arg == name) { // no argument: every case, for a plain run
            ran = true;
            ok = run() && ok;
        }
    }
    if (!ran) {
        std::println(stderr, "no case named `{}`", arg);
    }
    return ok && ran ? EXIT_SUCCESS : EXIT_FAILURE;
}
