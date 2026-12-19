#include <convert/convert.hpp>

#include <algorithm>

namespace convert {

std::optional<double> length(double value, std::string_view from, std::string_view to) {
    const auto all = units();
    const auto a = std::ranges::find(all, from, &Unit::name);
    const auto b = std::ranges::find(all, to, &Unit::name);
    if (a == all.end() || b == all.end()) {
        return std::nullopt;
    }
    return value * a->meters / b->meters;
}

} // namespace convert
