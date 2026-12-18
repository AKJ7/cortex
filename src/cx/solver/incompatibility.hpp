#pragma once

// Internal PubGrub data types, shared by the solver and the failure reporter.

#include "cx/solver/provider.hpp"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace cx::solver {

/// A statement about one package: "p ∈ S" (positive) or "p ∉ S" (negative).
/// A negative term is also true when the package is not selected at all.
struct Term {
    PackageId package = kRoot;
    bool positive = true;
    VersionSet set;

    /// "Anything goes" for a package: true whether or not it is selected.
    static Term any(PackageId package) { return {package, false, VersionSet::empty()}; }

    [[nodiscard]] Term negate() const { return {package, !positive, set}; }

    /// Both terms must refer to the same package.
    [[nodiscard]] Term intersect(const Term& other) const {
        if (positive && other.positive) {
            return {package, true, set.intersect(other.set)};
        }
        if (positive) {
            return {package, true, set.minus(other.set)};
        }
        if (other.positive) {
            return {package, true, other.set.minus(set)};
        }
        return {package, false, set.unite(other.set)};
    }

    [[nodiscard]] Term difference(const Term& other) const { return intersect(other.negate()); }

    /// No assignment can make this term true.
    [[nodiscard]] bool is_empty() const { return positive && set.is_empty(); }
    /// Always true, so it constrains nothing.
    [[nodiscard]] bool is_any() const { return !positive && set.is_empty(); }

    /// Every assignment satisfying this term also satisfies `other` (this ⊆ other).
    [[nodiscard]] bool satisfies(const Term& other) const { return intersect(other) == *this; }

    bool operator==(const Term&) const = default;
};

using IncompatId = std::uint32_t;

/// A set of terms that must not all be true at the same time.
struct Incompatibility {
    struct Root {};             // {root ∉ {v}}: the root package must be selected
    struct NoVersions {};       // {p ∈ S}: no candidate version of p is in S
    struct FromDependency {     // {p ∈ S, q ∉ R}: every version of p in S depends on q R
        std::string origin = {}; // set when R replaced p's own requirement (`[resolver.overrides]`)
    };
    struct Unavailable {        // {p ∈ S}: those versions cannot be used
        std::string reason;
    };
    struct Constrained { // {p ∈ S}: S is outside a constraint on p (`[resolver.constraints]`)
        std::string origin;
    };
    struct Derived {            // learned during conflict resolution
        IncompatId conflict;
        IncompatId other;
    };
    using Cause = std::variant<Root, NoVersions, FromDependency, Unavailable, Constrained, Derived>;

    std::vector<Term> terms; // at most one term per package
    Cause cause;

    [[nodiscard]] bool is_derived() const { return std::holds_alternative<Derived>(cause); }
    [[nodiscard]] const Term* find(PackageId package) const {
        for (const auto& t : terms) {
            if (t.package == package) {
                return &t;
            }
        }
        return nullptr;
    }
};

/// Merges terms that refer to the same package (by intersection) and drops terms
/// that constrain nothing, keeping the first-seen order of packages.
std::vector<Term> normalize_terms(std::vector<Term> terms);

} // namespace cx::solver
