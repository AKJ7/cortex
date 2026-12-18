#include <chart/chart.hpp>
#include <print>
#include <report/report.hpp>
#include <ticker/ticker.hpp>
#include <units/units.hpp>

int main() {
    std::println("units {}, ticker {}: {} {}", units::version, ticker::version, report::distance(2.5), chart::bar(2.5));
    return 0;
}
