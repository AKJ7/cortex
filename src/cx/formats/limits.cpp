/**
 * @file limits.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Checking an archive against its limits.
 */
#include "cx/formats/limits.hpp"

#include <algorithm>
#include <format>
#include <string>

namespace cx::archive {
namespace {

/// "; raise `archive.max-size` in config.toml if you trust it", where that applies.
std::string advice(const Limits& limits, std::string_view key) {
    return limits.configurable ? std::format("; if you trust it, raise `archive.{}` in config.toml", key)
                               : std::string{};
}

} // namespace

Limits Limits::unlimited() {
    return {.max_size = UINT64_MAX, .max_entries = UINT64_MAX, .max_ratio = UINT64_MAX, .max_path = UINT64_MAX};
}

std::uint64_t Limits::size_for(std::uint64_t packed) const {
    const auto by_ratio = packed != 0 && max_ratio > UINT64_MAX / packed ? UINT64_MAX : packed * max_ratio;
    return std::min(max_size, std::max(by_ratio, kRatioFloor));
}

Result<void> Limits::check_size(std::uint64_t unpacked, std::uint64_t packed) const {
    if (unpacked <= size_for(packed)) {
        return {};
    }
    if (unpacked > max_size) {
        return fail("the archive unpacks to more than the limit of {} bytes{}", max_size, advice(*this, "max-size"));
    }
    return fail("the archive unpacks to more than {} times its size, as decompression bombs do{}", max_ratio,
                advice(*this, "max-ratio"));
}

Result<void> Limits::check_entries(std::uint64_t entries) const {
    if (entries <= max_entries) {
        return {};
    }
    return fail("the archive has more entries than the limit of {}{}", max_entries, advice(*this, "max-entries"));
}

Result<void> Limits::check_path(std::string_view path) const {
    if (path.size() <= max_path) {
        return {};
    }
    return fail("the archive has a path of {} bytes, more than the limit of {}{}", path.size(), max_path,
                advice(*this, "max-path"));
}

} // namespace cx::archive
