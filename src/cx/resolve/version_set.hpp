/**
 * @file version_set.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Version sets as breakpoints of half-open intervals, and Cargo-style requirements.
 */
#pragma once

#include "cx/resolve/semver.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx {

/// A set of versions, stored as a union of half-open intervals [lo, hi).
///
/// Every version has an exact successor (Version::successor), so inclusive and
/// exclusive bounds can both be written as half-open intervals, and the algebra
/// below is exact. The representation is a sorted list of breakpoints: versions
/// in [p0, p1), [p2, p3), ... are in the set; an odd count means the last
/// interval is unbounded above. It is always normalized, so == is set equality.
class VersionSet {
public:
    VersionSet() = default; // empty

    static VersionSet empty() { return {}; }
    static VersionSet full();
    static VersionSet exact(const Version& v);
    /// [lo, hi); no `hi` means unbounded.
    static VersionSet between(const Version& lo, std::optional<Version> hi);
    static VersionSet at_least(const Version& lo) { return between(lo, std::nullopt); }
    static VersionSet below(const Version& hi) { return between(Version::lowest(), hi); }

    /// Parses a Cargo-style requirement: "1.2", "^1.2.3", "~1.2", "=1.2.3",
    /// ">=1.2, <1.5", "1.*", "*".
    static Result<VersionSet> parse_requirement(std::string_view requirement);

    [[nodiscard]] bool is_empty() const { return points_.empty(); }
    [[nodiscard]] bool is_full() const;
    [[nodiscard]] bool contains(const Version& v) const;
    /// If the set holds exactly one version (or one version and its build variants), returns it.
    [[nodiscard]] std::optional<Version> as_exact() const;

    [[nodiscard]] VersionSet complement() const;
    [[nodiscard]] VersionSet intersect(const VersionSet& other) const;
    [[nodiscard]] VersionSet unite(const VersionSet& other) const;
    [[nodiscard]] VersionSet minus(const VersionSet& other) const { return intersect(other.complement()); }
    [[nodiscard]] bool is_subset_of(const VersionSet& other) const { return intersect(other) == *this; }
    [[nodiscard]] bool is_disjoint(const VersionSet& other) const { return intersect(other).is_empty(); }

    /** @brief One interval of a set, as tools outside cx (pkg-config) understand it. */
    struct Range {
        /** Inclusive; nullopt: no lower bound. */
        std::optional<Version> lower;
        /** Exclusive; nullopt: no upper bound. */
        std::optional<Version> upper;
    };

    /**
     * @brief The set's intervals, lowest first.
     *
     * cx keeps `<2.0.0` as `<2.0.0-0` so pre-releases of 2.0.0 stay out; here such
     * bounds are given as the release (2.0.0).
     *
     * @return The intervals (none for the empty set)
     */
    [[nodiscard]] std::vector<Range> ranges() const;

    /// Human-readable form for error messages: "^1.2.0" style ranges are shown as
    /// ">=1.2.0, <2.0.0"; a single version as "1.2.3"; everything as "*".
    [[nodiscard]] std::string to_string() const;

    bool operator==(const VersionSet&) const = default;

private:
    explicit VersionSet(std::vector<Version> points) : points_(std::move(points)) {}

    template <typename Op>
    [[nodiscard]] VersionSet combine(const VersionSet& other, Op op) const;

    std::vector<Version> points_;
};

} // namespace cx
