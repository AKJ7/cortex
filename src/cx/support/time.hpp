/**
 * @file time.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Points in time as Unix seconds: RFC 3339 text, durations such as `7d`, and "now".
 *
 * The TOML parser has no dates, so times in index files and cx.toml are strings read here.
 * Everything is UTC and uses the proleptic Gregorian calendar, without leap seconds.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace cx::time {

/**
 * @brief Reads an RFC 3339 time, or a plain date.
 *
 * Accepts `2026-11-30T12:00:00Z`, fractional seconds (dropped), offsets such as `+02:00`,
 * a lowercase `t`/`z` or a space instead of `T`, and `2026-11-30` (midnight UTC).
 *
 * @param text The time
 * @return Unix seconds, or an error naming the expected form
 */
Result<std::int64_t> parse_rfc3339(std::string_view text);

/**
 * @brief Writes a time as RFC 3339 UTC, `2026-11-30T12:00:00Z`.
 *
 * @param seconds Unix seconds
 * @return The text, which parse_rfc3339() reads back unchanged
 */
std::string format_rfc3339(std::int64_t seconds);

/**
 * @brief Reads a duration: a whole number and `s`, `m`, `h`, `d` or `w` (`90d`, `12h`), or `0`.
 *
 * @param text The duration
 * @return Seconds, or an error naming the expected form
 */
Result<std::int64_t> parse_duration(std::string_view text);

/**
 * @brief The current time: `SOURCE_DATE_EPOCH` when it is set to a number, else the system clock.
 *
 * A CI run can pin what "now" means for cooldowns with `SOURCE_DATE_EPOCH`.
 *
 * @return Unix seconds
 */
std::int64_t now();

/**
 * @brief The system clock, ignoring `SOURCE_DATE_EPOCH` (for records of when something happened).
 *
 * @return Unix seconds
 */
std::int64_t system_now();

} // namespace cx::time
