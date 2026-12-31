#include <durations/durations.hpp>

#include <cstdio>
#include <print>

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        const auto duration = durations::parse(argv[i]);
        if (!duration) {
            std::println(stderr, "howlong: `{}` is not a duration such as 1h30m", argv[i]);
            return 1;
        }
        std::println("{} = {} s", argv[i], duration->count());
    }
}
