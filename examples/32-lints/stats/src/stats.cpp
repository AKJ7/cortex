#include <stats/stats.hpp>

#include <algorithm>
#include <numeric>

namespace stats {

double mean(std::span<const int> values) {
    if (values.empty()) {
        return 0.0;
    }
    const long long sum = std::accumulate(values.begin(), values.end(), 0LL);
    // `conversion = "deny"`: without the casts, these conversions would fail the build.
    return static_cast<double>(sum) / static_cast<double>(values.size());
}

int range(std::span<const int> values) {
    if (values.empty()) {
        return 0;
    }
    const auto [low, high] = std::ranges::minmax_element(values);
    return *high - *low;
}

} // namespace stats
