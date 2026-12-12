// A bench that times itself and writes the parts of nanobench's JSON output cx reads: for each
// benchmark its `name`, `batch` (bytes per iteration), `median(elapsed)` in seconds per iteration
// and `medianAbsolutePercentError(elapsed)`, the spread cx uses to tell a change from noise.
// With nanobench itself, render `ankerl::nanobench::templates::json()` to the same file.
#include <checksum/checksum.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Result {
    std::string name;
    double median = 0; // seconds per iteration
    double error = 0;  // median absolute percent error, as a fraction
    double batch = 1;
};

double median_of(std::vector<double> values) {
    std::ranges::sort(values);
    return values[values.size() / 2];
}

template <typename F> Result measure(std::string name, std::string_view data, F f) {
    constexpr int kRuns = 15;
    constexpr int kIterations = 50;
    std::vector<double> times;
    volatile std::uint32_t sink = 0;
    for (int run = 0; run < kRuns; ++run) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < kIterations; ++i) {
            sink = sink + f(data);
        }
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        times.push_back(elapsed.count() / kIterations);
    }
    const double median = median_of(times);
    std::vector<double> deviations;
    for (const double t : times) {
        deviations.push_back(std::abs(t - median) / median);
    }
    return {.name = std::move(name),
            .median = median,
            .error = median_of(deviations),
            .batch = static_cast<double>(data.size())};
}

} // namespace

int main() {
    const std::string data(64 * 1024, 'x');
    const std::vector<Result> results = {
        measure("adler32 64 KiB", data, checksum::adler32),
        measure("fnv1a 64 KiB", data, checksum::fnv1a),
    };
    for (const auto &r : results) {
        std::println("{:<16} {:8.3f} ns/byte  ±{:.1f}%", r.name, r.median * 1e9 / r.batch, r.error * 100);
    }
    if (const char *out = std::getenv("CX_BENCH_OUTPUT")) {
        std::ofstream file{out};
        file << "{\"results\": [";
        for (std::size_t i = 0; i < results.size(); ++i) {
            const auto &r = results[i];
            file << (i == 0 ? "" : ", ")
                 << std::format(R"json({{"name": "{}", "batch": {}, "median(elapsed)": {:e}, )json"
                                R"json("medianAbsolutePercentError(elapsed)": {:e}}})json",
                                r.name, r.batch, r.median, r.error);
        }
        file << "]}\n";
    }
}
