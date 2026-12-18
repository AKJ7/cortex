#pragma once

#include <span>

namespace stats {

/// The mean of `values`, 0 for none.
double mean(std::span<const int> values);

/// The largest value minus the smallest, 0 for none.
int range(std::span<const int> values);

} // namespace stats
