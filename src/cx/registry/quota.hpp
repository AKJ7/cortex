/**
 * @file quota.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief What `cx-registry` allows each publisher: how much they may store, and how often they may upload.
 *
 * A publisher is a user, with all their tokens, or a CI identity of trusted publishing. Tokens without a
 * user belong to the administrator and have no limits. The numbers come from the audit log, so they
 * survive a restart.
 */
#pragma once

#include "cx/registry/owners.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/** @brief The limits; 0 is "no limit". */
struct QuotaLimits {
    /** Bytes a publisher's archives and prebuilt binaries may take together. */
    std::uint64_t storage = 0;
    /** Uploads a publisher may send within an hour, accepted or not. */
    std::uint64_t uploads_per_hour = 0;
};

/** @brief Counts what publishers store and upload. Every function may be called from any thread. */
class Quota {
public:
    /**
     * @brief Starts from what the log says.
     *
     * @param limits The limits
     * @param events The log's events
     * @param size_of The stored size of a version, for events that don't record it
     */
    Quota(QuotaLimits limits, const std::vector<owners::Event>& events,
          const std::function<std::uint64_t(const owners::Event&)>& size_of);

    /**
     * @brief Whom an upload counts for.
     *
     * @param user The token's user, or empty
     * @param token The token's name
     * @return The publisher, or nullopt if no limit applies
     */
    static std::optional<std::string> publisher(const std::string& user, const std::string& token);

    /**
     * @brief Counts an upload that is about to be checked.
     *
     * @param publisher Who sends it
     * @param now The time, in Unix seconds
     * @return Nothing, or the seconds to wait when the publisher sent too many (this one isn't counted)
     */
    std::optional<std::int64_t> try_upload(const std::string& publisher, std::int64_t now);

    /**
     * @brief Whether `bytes` more fit into the publisher's quota.
     *
     * @param publisher Who publishes
     * @param bytes The size of the archive and binaries
     * @return Nothing, or an error with what is used and allowed
     */
    [[nodiscard]] Result<void> check_storage(const std::string& publisher, std::uint64_t bytes) const;

    /**
     * @brief Counts bytes that were stored.
     *
     * @param publisher Who published
     * @param bytes The size of the archive and binaries
     */
    void add_storage(const std::string& publisher, std::uint64_t bytes);

private:
    QuotaLimits limits_;
    mutable std::mutex lock_;
    std::map<std::string, std::uint64_t> stored_ = {};
    std::map<std::string, std::deque<std::int64_t>> uploads_ = {};
};

/** @brief The start of the name of a token that trusted publishing issued; the CI identity follows. */
inline constexpr std::string_view kTrustedTokenPrefix = "trusted publishing: ";

} // namespace cx::registry
