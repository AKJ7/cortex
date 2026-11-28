#include <greet.h>

#include <atomic>
#include <print>
#include <thread>
#include <vector>

int main() {
    std::atomic<int> done{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i) {
        workers.emplace_back([&] { ++done; });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    std::println("{}, on {} threads", greet_message(), done.load());
}
