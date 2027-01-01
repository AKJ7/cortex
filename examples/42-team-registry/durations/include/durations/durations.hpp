#pragma once

#include <chrono>
#include <optional>
#include <string_view>

namespace durations {

/// Reads hours, minutes and seconds: `1h30m`, `45s`. Nothing if `text` is something else.
std::optional<std::chrono::seconds> parse(std::string_view text);

} // namespace durations
