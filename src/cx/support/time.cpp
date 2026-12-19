/**
 * @file time.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief RFC 3339 times, durations and the current time.
 */
#include "cx/support/time.hpp"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <format>
#include <optional>
#include <system_error>

namespace cx::time {

namespace {

constexpr std::int64_t kDay = 86400;

/** Days since 1970-01-01 of a civil date (Howard Hinnant's days_from_civil). */
std::int64_t days_from_civil(std::int64_t y, std::int64_t m, std::int64_t d) {
    y -= m <= 2 ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

bool leap(std::int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

std::int64_t days_in_month(std::int64_t y, std::int64_t m) {
    constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && leap(y) ? 29 : kDays[m - 1];
}

/** Reads exactly `width` digits at `pos`, advancing it. */
std::optional<std::int64_t> digits(std::string_view text, std::size_t& pos, std::size_t width) {
    if (pos + width > text.size()) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    for (std::size_t i = pos; i < pos + width; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return std::nullopt;
        }
        value = value * 10 + (text[i] - '0');
    }
    pos += width;
    return value;
}

bool expect(std::string_view text, std::size_t& pos, char c) {
    if (pos < text.size() && text[pos] == c) {
        ++pos;
        return true;
    }
    return false;
}

std::optional<std::int64_t> parse(std::string_view text) {
    std::size_t pos = 0;
    const auto year = digits(text, pos, 4);
    if (!year || !expect(text, pos, '-')) {
        return std::nullopt;
    }
    const auto month = digits(text, pos, 2);
    if (!month || *month < 1 || *month > 12 || !expect(text, pos, '-')) {
        return std::nullopt;
    }
    const auto day = digits(text, pos, 2);
    if (!day || *day < 1 || *day > days_in_month(*year, *month)) {
        return std::nullopt;
    }
    const std::int64_t date = days_from_civil(*year, *month, *day) * kDay;
    if (pos == text.size()) {
        return date;
    }
    if (text[pos] != 'T' && text[pos] != 't' && text[pos] != ' ') {
        return std::nullopt;
    }
    ++pos;
    const auto hour = digits(text, pos, 2);
    if (!hour || *hour > 23 || !expect(text, pos, ':')) {
        return std::nullopt;
    }
    const auto minute = digits(text, pos, 2);
    if (!minute || *minute > 59 || !expect(text, pos, ':')) {
        return std::nullopt;
    }
    const auto second = digits(text, pos, 2);
    if (!second || *second > 60) {
        return std::nullopt;
    }
    if (expect(text, pos, '.')) {
        const std::size_t start = pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            ++pos;
        }
        if (pos == start) {
            return std::nullopt;
        }
    }
    std::int64_t offset = 0;
    if (expect(text, pos, 'Z') || expect(text, pos, 'z')) {
        offset = 0;
    } else if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
        const std::int64_t sign = text[pos] == '-' ? -1 : 1;
        ++pos;
        const auto oh = digits(text, pos, 2);
        if (!oh || *oh > 23 || !expect(text, pos, ':')) {
            return std::nullopt;
        }
        const auto om = digits(text, pos, 2);
        if (!om || *om > 59) {
            return std::nullopt;
        }
        offset = sign * (*oh * 3600 + *om * 60);
    } else {
        return std::nullopt;
    }
    if (pos != text.size()) {
        return std::nullopt;
    }
    return date + *hour * 3600 + *minute * 60 + *second - offset;
}

} // namespace

Result<std::int64_t> parse_rfc3339(std::string_view text) {
    if (const auto seconds = parse(text)) {
        return *seconds;
    }
    return fail("invalid time `{}`: use an RFC 3339 time such as `2026-11-30T12:00:00Z`, or a date such as "
                "`2026-11-30`",
                text);
}

std::string format_rfc3339(std::int64_t seconds) {
    const std::int64_t days = (seconds >= 0 ? seconds : seconds - (kDay - 1)) / kDay;
    const std::int64_t secs = seconds - days * kDay;
    // Howard Hinnant's civil_from_days.
    const std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const std::int64_t day = doy - (153 * mp + 2) / 5 + 1;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
    const std::int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", year, month, day, secs / 3600, secs % 3600 / 60,
                       secs % 60);
}

Result<std::int64_t> parse_duration(std::string_view text) {
    std::int64_t n = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    const std::string_view unit{ptr, static_cast<std::size_t>(text.data() + text.size() - ptr)};
    std::int64_t scale = 0;
    if (unit == "s" || (unit.empty() && n == 0)) {
        scale = 1;
    } else if (unit == "m") {
        scale = 60;
    } else if (unit == "h") {
        scale = 3600;
    } else if (unit == "d") {
        scale = kDay;
    } else if (unit == "w") {
        scale = 7 * kDay;
    }
    if (ec != std::errc{} || n < 0 || scale == 0) {
        return fail("invalid duration `{}`: use a number and s, m, h, d or w, e.g. `7d`", text);
    }
    return n * scale;
}

std::int64_t system_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::int64_t now() {
    if (const char* epoch = std::getenv("SOURCE_DATE_EPOCH"); epoch != nullptr) {
        const std::string_view text{epoch};
        std::int64_t value = 0;
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec == std::errc{} && ptr == text.data() + text.size() && !text.empty()) {
            return value;
        }
    }
    return system_now();
}

} // namespace cx::time
