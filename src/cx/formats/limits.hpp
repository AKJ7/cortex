/**
 * @file limits.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Limits on what reading an untrusted file may cost: archives' sizes and nesting depth.
 *
 * Archives come from registries, uploads and upstream projects. A few kilobytes can unpack to
 * terabytes, so every reader takes `Limits` and stops at the first one that is passed.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace cx::archive {

/** @brief The deepest nesting of tables, arrays and parentheses the hand-written parsers follow. */
inline constexpr std::size_t kMaxNesting = 128;

/**
 * @brief What unpacking one archive may use. The defaults leave ample room for real packages.
 */
struct Limits {
    /** The most bytes it may unpack to (`archive.max-size`), copies made for hard links included. */
    std::uint64_t max_size = std::uint64_t{4} << 30;
    /** The most entries it may have (`archive.max-entries`). */
    std::uint64_t max_entries = 500'000;
    /** How many times its own size it may unpack to (`archive.max-ratio`), past `kRatioFloor` bytes. */
    std::uint64_t max_ratio = 250;
    /** The longest path it may contain, in bytes (`archive.max-path`). */
    std::uint64_t max_path = 4096;
    /** Whether config.toml sets the limits, so that errors say which key raises them. */
    bool configurable = true;

    /** Below this, an archive's ratio doesn't matter: a small file of zeros compresses a thousandfold. */
    static constexpr std::uint64_t kRatioFloor = std::uint64_t{64} << 20;

    /**
     * @brief No limits, for archives whose SHA-256 cx itself pins (compilers and tools) and has checked.
     *
     * @return Limits that nothing passes
     */
    static Limits unlimited();

    /**
     * @brief How many bytes an archive of `packed` bytes may unpack to, by size and by ratio.
     *
     * @param packed The archive's size
     * @return The smaller of the two limits
     */
    [[nodiscard]] std::uint64_t size_for(std::uint64_t packed) const;

    /**
     * @brief Checks the bytes unpacked so far.
     *
     * @param unpacked The bytes unpacked
     * @param packed The compressed bytes they came from
     * @return Nothing, or an error that names the limit
     */
    [[nodiscard]] Result<void> check_size(std::uint64_t unpacked, std::uint64_t packed) const;

    /**
     * @brief Checks the number of entries so far.
     *
     * @param entries The entries read
     * @return Nothing, or an error that names the limit
     */
    [[nodiscard]] Result<void> check_entries(std::uint64_t entries) const;

    /**
     * @brief Checks an entry's path.
     *
     * @param path The path as stored
     * @return Nothing, or an error that names the limit
     */
    [[nodiscard]] Result<void> check_path(std::string_view path) const;
};

} // namespace cx::archive
