#include <durations/durations.hpp>

#include <print>

int main() {
    std::println("A working day has {} seconds.", durations::parse("8h").value().count());
}
