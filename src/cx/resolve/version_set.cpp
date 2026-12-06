/**
 * @file version_set.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Version sets as breakpoints of half-open intervals, and Cargo-style requirements.
 */
#include "cx/resolve/version_set.hpp"

#include <algorithm>
#include <cstddef>
#include <ranges>

namespace cx {
namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

/// A possibly partial version from a requirement: "1", "1.2", "1.2.3-pre", "1.*".
struct Partial {
    Version version;      // missing parts are 0
    int components = 0;   // how many of major/minor/patch were given (wildcards don't count)
    bool wildcard = false; // "1.*"
};

Result<Partial> parse_partial(std::string_view text, std::string_view whole) {
    Partial p;
    // Split off pre-release/build so the dots in them are not taken as components.
    std::string_view numbers = text;
    std::string_view suffix;
    if (auto pos = text.find_first_of("-+"); pos != std::string_view::npos) {
        numbers = text.substr(0, pos);
        suffix = text.substr(pos);
    }
    std::vector<std::string_view> parts;
    for (auto part : numbers | std::views::split('.')) {
        parts.emplace_back(part.begin(), part.end());
    }
    if (parts.empty() || parts.size() > 3) {
        return fail("invalid version requirement `{}`", whole);
    }
    std::uint64_t values[3] = {0, 0, 0};
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (parts[i] == "*" || parts[i] == "x" || parts[i] == "X") {
            if (!suffix.empty()) {
                return fail("invalid version requirement `{}`: wildcards cannot have a pre-release", whole);
            }
            p.wildcard = true;
            break;
        }
        if (p.components != static_cast<int>(i)) {
            return fail("invalid version requirement `{}`", whole);
        }
        auto parsed = Version::parse(std::format("{}.0.0", parts[i]));
        if (!parsed) {
            return fail("invalid version requirement `{}`: `{}` is not a number", whole, parts[i]);
        }
        values[i] = parsed->major;
        p.components = static_cast<int>(i) + 1;
    }
    if (!suffix.empty() && p.components != 3) {
        return fail("invalid version requirement `{}`: a pre-release needs MAJOR.MINOR.PATCH", whole);
    }
    auto full = Version::parse(std::format("{}.{}.{}{}", values[0], values[1], values[2], suffix));
    if (!full) {
        return fail("invalid version requirement `{}`: {}", whole, full.error().message());
    }
    p.version = std::move(*full);
    return p;
}

Version make(std::uint64_t major, std::uint64_t minor, std::uint64_t patch) { return Version{major, minor, patch, {}, {}}; }

/// The release that starts the next "compatibility group" when only `components`
/// leading parts are significant: 1.2.3 with 1 component -> 2.0.0, with 2 -> 1.3.0.
Version bump(const Version& v, int components) {
    switch (components) {
    case 0: return make(0, 0, 0); // unused
    case 1: return make(v.major + 1, 0, 0);
    case 2: return make(v.major, v.minor + 1, 0);
    default: return make(v.major, v.minor, v.patch + 1);
    }
}

/// Upper bounds exclude the pre-releases of the bound: "<2.0.0" means "< 2.0.0-0".
Version exclusive_upper(const Version& release) {
    Version v = release;
    v.pre = {Version::Identifier{std::uint64_t{0}}};
    return v;
}

Result<VersionSet> parse_comparator(std::string_view text, std::string_view whole) {
    text = trim(text);
    if (text.empty()) {
        return fail("invalid version requirement `{}`: empty comparator", whole);
    }
    if (text == "*") {
        return VersionSet::full();
    }
    std::string_view op;
    for (std::string_view candidate : {">=", "<=", ">", "<", "=", "^", "~"}) {
        if (text.starts_with(candidate)) {
            op = candidate;
            text = trim(text.substr(candidate.size()));
            break;
        }
    }
    return parse_partial(text, whole).and_then([&](const Partial& p) -> Result<VersionSet> {
        if (p.wildcard && !op.empty()) {
            return fail("invalid version requirement `{}`: wildcards cannot follow `{}`", whole, op);
        }
        const Version& v = p.version;
        const int n = p.components;
        if (n == 0) {
            return VersionSet::full(); // a bare wildcard such as "x"
        }
        if (op.empty() || op == "^") {
            // Caret: the left-most non-zero component (among those given) must match.
            int significant = 1;
            if (v.major == 0 && n >= 2) {
                significant = (v.minor == 0 && n == 3) ? 3 : 2;
            }
            if (v.major == 0 && v.minor == 0 && n == 2) {
                significant = 2;
            }
            return VersionSet::between(v, exclusive_upper(bump(v, significant)));
        }
        if (op == "~") {
            return VersionSet::between(v, exclusive_upper(bump(v, n == 1 ? 1 : 2)));
        }
        if (op == "=") {
            return n == 3 ? VersionSet::exact(v) : VersionSet::between(v, exclusive_upper(bump(v, n)));
        }
        if (op == ">=") {
            return VersionSet::at_least(v);
        }
        if (op == ">") {
            return n == 3 ? VersionSet::at_least(v.successor()) : VersionSet::at_least(bump(v, n));
        }
        if (op == "<") {
            return VersionSet::below(v.is_prerelease() ? v : exclusive_upper(v));
        }
        // "<="
        return VersionSet::below(n == 3 ? v.successor() : exclusive_upper(bump(v, n)));
    });
}

/// The exclusive upper bound of "^v" for a full MAJOR.MINOR.PATCH version.
Version caret_upper(const Version& v) {
    const int significant = v.major != 0 ? 1 : v.minor != 0 ? 2 : 3;
    return exclusive_upper(bump(v, significant));
}

/// Whether `v` is the successor of a release (its pre-release is exactly "0").
bool is_release_successor(const Version& v) {
    return v.pre.size() == 1 && v.pre[0].index() == 0 && std::get<0>(v.pre[0]) == 0;
}

} // namespace

VersionSet VersionSet::full() { return VersionSet{{Version::lowest()}}; }

VersionSet VersionSet::exact(const Version& v) {
    Version lo = v;
    lo.build.clear();
    return VersionSet{{lo, lo.successor()}};
}

VersionSet VersionSet::between(const Version& lo, std::optional<Version> hi) {
    Version l = lo;
    l.build.clear();
    if (hi && *hi <= l) {
        return {};
    }
    std::vector<Version> points{std::move(l)};
    if (hi) {
        hi->build.clear();
        points.push_back(std::move(*hi));
    }
    return VersionSet{std::move(points)};
}

bool VersionSet::is_full() const { return points_.size() == 1 && points_[0] == Version::lowest(); }

bool VersionSet::contains(const Version& v) const {
    // The number of breakpoints <= v is odd exactly when v lies inside an interval.
    const auto count = std::ranges::upper_bound(points_, v) - points_.begin();
    return count % 2 == 1;
}

std::optional<Version> VersionSet::as_exact() const {
    if (points_.size() == 2 && points_[0].successor() == points_[1]) {
        return points_[0];
    }
    return std::nullopt;
}

VersionSet VersionSet::complement() const {
    auto points = points_;
    if (!points.empty() && points.front() == Version::lowest()) {
        points.erase(points.begin());
    } else {
        points.insert(points.begin(), Version::lowest());
    }
    return VersionSet{std::move(points)};
}

template <typename Op>
VersionSet VersionSet::combine(const VersionSet& other, Op op) const {
    // Sweep over the breakpoints of both sets in order, tracking membership.
    std::vector<Version> out;
    std::size_t i = 0;
    std::size_t j = 0;
    bool in_a = false;
    bool in_b = false;
    bool in_out = false;
    while (i < points_.size() || j < other.points_.size()) {
        const Version* next = nullptr;
        if (j >= other.points_.size() || (i < points_.size() && points_[i] <= other.points_[j])) {
            next = &points_[i];
        } else {
            next = &other.points_[j];
        }
        const Version point = *next;
        if (i < points_.size() && points_[i] == point) {
            in_a = !in_a;
            ++i;
        }
        if (j < other.points_.size() && other.points_[j] == point) {
            in_b = !in_b;
            ++j;
        }
        if (const bool now = op(in_a, in_b); now != in_out) {
            out.push_back(point);
            in_out = now;
        }
    }
    return VersionSet{std::move(out)};
}

VersionSet VersionSet::intersect(const VersionSet& other) const {
    return combine(other, [](bool a, bool b) { return a && b; });
}

VersionSet VersionSet::unite(const VersionSet& other) const {
    return combine(other, [](bool a, bool b) { return a || b; });
}

Result<VersionSet> VersionSet::parse_requirement(std::string_view requirement) {
    VersionSet result = full();
    bool any = false;
    for (auto part : requirement | std::views::split(',')) {
        auto comparator = parse_comparator(std::string_view{part.begin(), part.end()}, requirement);
        if (!comparator) {
            return comparator;
        }
        result = result.intersect(*comparator);
        any = true;
    }
    if (!any) {
        return fail("empty version requirement");
    }
    return result;
}

std::vector<VersionSet::Range> VersionSet::ranges() const {
    const auto release_of = [](const Version& v) { return is_release_successor(v) ? v.release() : v; };
    std::vector<Range> out;
    for (std::size_t k = 0; k < points_.size(); k += 2) {
        Range range;
        if (points_[k] != Version::lowest()) {
            range.lower = release_of(points_[k]);
        }
        if (k + 1 < points_.size()) {
            range.upper = release_of(points_[k + 1]);
        }
        out.push_back(std::move(range));
    }
    return out;
}

std::string VersionSet::to_string() const {
    if (points_.empty()) {
        return "<none>";
    }
    if (is_full()) {
        return "*";
    }
    const auto show_lower = [](const Version& v) {
        // [1.2.4-0, ...) is how ">1.2.3" and "^1.2.4 pre-releases included" are stored.
        return is_release_successor(v) ? std::format(">={}", v.release()) : std::format(">={}", v);
    };
    const auto show_upper = [](const Version& v) {
        return is_release_successor(v) ? std::format("<{}", v.release()) : std::format("<{}", v);
    };
    std::string out;
    for (std::size_t k = 0; k < points_.size(); k += 2) {
        if (!out.empty()) {
            out += " || ";
        }
        const Version& lo = points_[k];
        const bool bounded = k + 1 < points_.size();
        if (bounded && lo.successor() == points_[k + 1]) {
            out += lo.to_string();
            continue;
        }
        if (bounded && !lo.is_prerelease() && points_[k + 1] == caret_upper(lo)) {
            out += "^" + lo.to_string();
            continue;
        }
        std::string piece;
        if (lo != Version::lowest()) {
            piece = show_lower(lo);
        }
        if (bounded) {
            piece += (piece.empty() ? "" : ", ") + show_upper(points_[k + 1]);
        }
        out += piece;
    }
    return out;
}

} // namespace cx
