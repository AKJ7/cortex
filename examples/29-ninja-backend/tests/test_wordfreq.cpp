#include <wordfreq/wordfreq.hpp>

#include <cstdlib>
#include <print>

int main() {
    const auto top = wordfreq::most_frequent("b a b c b a", 2);
    if (top.size() != 2 || top[0].first != "b" || top[0].second != 3 || top[1].first != "a") {
        std::println(stderr, "expected b: 3, a: 2");
        return EXIT_FAILURE;
    }
    if (!wordfreq::most_frequent("", 5).empty()) {
        std::println(stderr, "an empty text has no words");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
