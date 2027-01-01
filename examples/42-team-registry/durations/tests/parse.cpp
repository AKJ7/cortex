#include <durations/durations.hpp>

#include <chrono>

int main() {
    using namespace std::chrono_literals;
    const bool ok = durations::parse("1h30m") == 90min && durations::parse("45s") == 45s && !durations::parse("") &&
                    !durations::parse("10") && !durations::parse("-1h");
    return ok ? 0 : 1;
}
