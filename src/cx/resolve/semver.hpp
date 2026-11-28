#pragma once

#include "cx/support/error.hpp"

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace cx {

/// A semver 2.0 version. Build metadata is kept for display but ignored when comparing.
struct Version {
    using Identifier = std::variant<std::uint64_t, std::string>; // numeric < alphanumeric

    std::uint64_t major = 0;
    std::uint64_t minor = 0;
    std::uint64_t patch = 0;
    std::vector<Identifier> pre; // empty = a release
    std::string build;

    /// Parses "1.2.3", "1.2.3-beta.1", "1.2.3+build". All three numbers are required.
    static Result<Version> parse(std::string_view text);

    /// The smallest possible version, 0.0.0-0.
    static Version lowest();

    /// The smallest version greater than this one (1.2.3 -> 1.2.4-0, 1.2.3-a -> 1.2.3-a.0).
    [[nodiscard]] Version successor() const;

    [[nodiscard]] bool is_prerelease() const { return !pre.empty(); }
    /// The same version without pre-release and build parts.
    [[nodiscard]] Version release() const { return {major, minor, patch, {}, {}}; }

    [[nodiscard]] std::string to_string() const;

    friend std::strong_ordering operator<=>(const Version& a, const Version& b);
    friend bool operator==(const Version& a, const Version& b) { return (a <=> b) == 0; }
};

} // namespace cx

template <>
struct std::formatter<cx::Version> : std::formatter<std::string> {
    auto format(const cx::Version& v, std::format_context& ctx) const {
        return std::formatter<std::string>::format(v.to_string(), ctx);
    }
};
