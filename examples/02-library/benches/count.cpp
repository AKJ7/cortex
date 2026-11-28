// A benchmark is just a program; cx builds it with the release profile and runs it.
#include <textstats/textstats.hpp>

#include <chrono>
#include <print>
#include <string>

int main() {
    std::string text;
    for (int i = 0; i < 100'000; ++i) {
        text += "the quick brown fox jumps over the lazy dog\n";
    }
    const auto start = std::chrono::steady_clock::now();
    std::size_t words = 0;
    for (int i = 0; i < 20; ++i) {
        words += textstats::count(text).words;
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    std::println("count: {:.1f} ms for 20 x {} bytes ({} words)", elapsed.count(), text.size(), words);
}
