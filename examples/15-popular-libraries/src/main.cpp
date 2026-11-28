#include <popular_libs/popular_libs.hpp>

#include <spdlog/spdlog.h>

int main() {
    const auto report = popular_libs::build_report("popular_libs");
    spdlog::info("built with\n{}", report);
    spdlog::info("{}", popular_libs::summary(report));
    if (const auto reply = popular_libs::echo("hello over TCP")) {
        spdlog::info("asio echoed: {}", *reply);
    }
}
