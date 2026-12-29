/**
 * @file quota.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Counting what publishers store and upload.
 */
#include "cx/registry/quota.hpp"

#include <format>

namespace cx::registry {
namespace {

constexpr std::int64_t kHour = 3600;

std::string mebibytes(std::uint64_t bytes) {
    return std::format("{:.1f} MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

} // namespace

Quota::Quota(QuotaLimits limits, const std::vector<owners::Event>& events,
             const std::function<std::uint64_t(const owners::Event&)>& size_of)
    : limits_(limits) {
    for (const auto& event : events) {
        if (event.action != "publish") {
            continue;
        }
        if (const auto who = publisher(event.user, event.token)) {
            stored_[*who] += event.size ? *event.size : size_of(event);
            uploads_[*who].push_back(event.time); // try_upload() drops the old ones
        }
    }
}

std::optional<std::string> Quota::publisher(const std::string& user, const std::string& token) {
    if (!user.empty()) {
        return user;
    }
    return token.starts_with(kTrustedTokenPrefix) ? std::optional{token} : std::nullopt;
}

std::optional<std::int64_t> Quota::try_upload(const std::string& publisher, std::int64_t now) {
    if (limits_.uploads_per_hour == 0) {
        return std::nullopt;
    }
    const std::scoped_lock guard{lock_};
    auto& times = uploads_[publisher];
    while (!times.empty() && times.front() <= now - kHour) {
        times.pop_front();
    }
    if (times.size() >= limits_.uploads_per_hour) {
        return times.front() + kHour - now;
    }
    times.push_back(now);
    return std::nullopt;
}

Result<void> Quota::check_storage(const std::string& publisher, std::uint64_t bytes) const {
    if (limits_.storage == 0) {
        return {};
    }
    const std::scoped_lock guard{lock_};
    const auto it = stored_.find(publisher);
    const auto used = it == stored_.end() ? 0 : it->second;
    if (used <= limits_.storage && bytes <= limits_.storage - used) {
        return {};
    }
    return fail("`{}` has {} of {} left on this registry, and this upload needs {}; ask the administrator for more",
                publisher, mebibytes(limits_.storage > used ? limits_.storage - used : 0), mebibytes(limits_.storage),
                mebibytes(bytes));
}

void Quota::add_storage(const std::string& publisher, std::uint64_t bytes) {
    const std::scoped_lock guard{lock_};
    stored_[publisher] += bytes;
}

} // namespace cx::registry
