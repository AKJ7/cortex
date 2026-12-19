#pragma once

#include <optional>
#include <span>
#include <string_view>

namespace convert {

/// A unit of length.
struct Unit {
    std::string_view name;
    double meters;
};

/// Every unit, from the table the build script generated out of data/units.csv.
std::span<const Unit> units();

/// `value` in `from` expressed in `to`, or nothing for an unknown unit.
std::optional<double> length(double value, std::string_view from, std::string_view to);

} // namespace convert
