/**
 * @file pubgrub.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The PubGrub version solver: unit propagation, decisions and conflict resolution.
 */
#include "cx/solver/pubgrub.hpp"

#include "cx/solver/incompatibility.hpp"
#include "cx/solver/report.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>

namespace cx::solver {

std::vector<Term> normalize_terms(std::vector<Term> terms) {
    std::vector<Term> out;
    for (auto& term : terms) {
        auto it = std::ranges::find(out, term.package, &Term::package);
        if (it == out.end()) {
            out.push_back(std::move(term));
        } else {
            *it = it->intersect(term);
        }
    }
    std::erase_if(out, [](const Term& t) { return t.is_any(); });
    return out;
}

namespace {

/// One entry of the partial solution.
struct Assignment {
    Term term;
    std::uint32_t level = 0;
    std::optional<IncompatId> cause; // nullopt: a decision
};

enum class Relation { Satisfied, AlmostSatisfied, Contradicted, Inconclusive };

class Solver {
public:
    Solver(DependencyProvider& provider, Version root_version)
        : provider_(provider), root_version_(std::move(root_version)) {}

    Result<SolveOutcome> run() {
        add({{Term{kRoot, false, VersionSet::exact(root_version_)}}, Incompatibility::Root{}});
        PackageId next = kRoot;
        while (true) {
            if (auto failure = propagate(next)) {
                return SolveOutcome{NoSolution{explain(incompats_, *failure, provider_)}};
            }
            auto chosen = choose_package_version();
            if (!chosen) {
                return forward_error(chosen);
            }
            if (!*chosen) {
                return SolveOutcome{Solution{decisions_}};
            }
            next = **chosen;
        }
    }

private:
    DependencyProvider& provider_;
    Version root_version_;

    std::vector<Incompatibility> incompats_;
    // Learned and external incompatibilities, by the packages they mention.
    std::map<PackageId, std::vector<IncompatId>> by_package_;

    std::vector<Assignment> assignments_;
    std::map<PackageId, Term> accumulated_; // intersection of a package's assignments
    std::map<PackageId, Version> decisions_;
    std::uint32_t level_ = 0;

    std::map<PackageId, std::vector<Version>> version_cache_;
    std::set<std::pair<PackageId, std::string>> expanded_; // versions whose dependencies were added
    std::set<PackageId> constrained_;                      // packages whose constraints were added

    // --- incompatibilities ------------------------------------------------

    IncompatId store(Incompatibility incompat) {
        incompats_.push_back(std::move(incompat));
        return static_cast<IncompatId>(incompats_.size() - 1);
    }

    void index(IncompatId id) {
        for (const auto& term : incompats_[id].terms) {
            by_package_[term.package].push_back(id);
        }
    }

    IncompatId add(Incompatibility incompat) {
        incompat.terms = normalize_terms(std::move(incompat.terms));
        const auto id = store(std::move(incompat));
        index(id);
        // A package's constraints join the first time it appears, before anything is derived
        // about it, so propagation sees them whenever the package becomes required.
        std::vector<PackageId> fresh;
        for (const auto& term : incompats_[id].terms) {
            if (constrained_.insert(term.package).second) {
                fresh.push_back(term.package);
            }
        }
        for (const auto package : fresh) {
            for (const auto& constraint : provider_.constraints(package)) {
                if (!constraint.allowed.is_full()) {
                    add({{Term{package, true, constraint.allowed.complement()}},
                         Incompatibility::Constrained{constraint.origin}});
                }
            }
        }
        return id;
    }

    // --- partial solution -------------------------------------------------

    [[nodiscard]] Term accumulated(PackageId package) const {
        auto it = accumulated_.find(package);
        return it == accumulated_.end() ? Term::any(package) : it->second;
    }

    void assign(Term term, std::optional<IncompatId> cause) {
        const auto package = term.package;
        accumulated_.insert_or_assign(package, accumulated(package).intersect(term));
        assignments_.push_back({std::move(term), level_, cause});
    }

    void decide(PackageId package, const Version& version) {
        ++level_;
        decisions_.insert_or_assign(package, version);
        assign(Term{package, true, VersionSet::exact(version)}, std::nullopt);
    }

    void backtrack(std::uint32_t level) {
        std::erase_if(assignments_, [&](const Assignment& a) { return a.level > level; });
        std::erase_if(decisions_, [&](const auto& entry) {
            return std::ranges::none_of(assignments_, [&](const Assignment& a) {
                return !a.cause && a.term.package == entry.first;
            });
        });
        accumulated_.clear();
        for (const auto& a : assignments_) {
            accumulated_.insert_or_assign(a.term.package, accumulated(a.term.package).intersect(a.term));
        }
        level_ = level;
    }

    struct RelationResult {
        Relation relation;
        std::size_t unsatisfied = 0; // index of the inconclusive term when AlmostSatisfied
    };

    [[nodiscard]] RelationResult relation(IncompatId id) const {
        const auto& terms = incompats_[id].terms;
        std::optional<std::size_t> inconclusive;
        for (std::size_t i = 0; i < terms.size(); ++i) {
            const Term acc = accumulated(terms[i].package);
            if (acc.satisfies(terms[i])) {
                continue;
            }
            if (acc.intersect(terms[i]).is_empty()) {
                return {Relation::Contradicted};
            }
            if (inconclusive) {
                return {Relation::Inconclusive};
            }
            inconclusive = i;
        }
        return inconclusive ? RelationResult{Relation::AlmostSatisfied, *inconclusive}
                            : RelationResult{Relation::Satisfied};
    }

    // --- unit propagation -------------------------------------------------

    /// Returns the root incompatibility if solving has failed.
    std::optional<IncompatId> propagate(PackageId start) {
        std::vector<PackageId> changed{start};
        while (!changed.empty()) {
            const PackageId package = changed.back();
            changed.pop_back();
            // Copy: conflict resolution may add incompatibilities for this package.
            const auto ids = by_package_[package];
            for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
                const auto rel = relation(*it);
                if (rel.relation == Relation::Satisfied) {
                    const auto resolved = resolve_conflict(*it);
                    if (resolved.failed) {
                        return resolved.id;
                    }
                    // After backjumping, the learned incompatibility is almost satisfied.
                    const auto learned = relation(resolved.id);
                    const Term& term = incompats_[resolved.id].terms[learned.unsatisfied];
                    assign(term.negate(), resolved.id);
                    changed = {term.package};
                    break;
                }
                if (rel.relation == Relation::AlmostSatisfied) {
                    const Term& term = incompats_[*it].terms[rel.unsatisfied];
                    assign(term.negate(), *it);
                    if (!std::ranges::contains(changed, term.package)) {
                        changed.push_back(term.package);
                    }
                }
            }
        }
        return std::nullopt;
    }

    // --- conflict resolution ----------------------------------------------

    struct Resolved {
        bool failed;
        IncompatId id;
    };

    /// For every term, the index of the earliest assignment at which the partial
    /// solution (up to and including it) satisfies the term.
    [[nodiscard]] std::vector<std::size_t> satisfier_indices(const std::vector<Term>& terms) const {
        std::vector<std::size_t> found(terms.size(), assignments_.size());
        std::map<PackageId, Term> acc;
        for (std::size_t i = 0; i < assignments_.size(); ++i) {
            const auto& a = assignments_[i];
            auto [it, inserted] = acc.try_emplace(a.term.package, a.term);
            if (!inserted) {
                it->second = it->second.intersect(a.term);
            }
            for (std::size_t k = 0; k < terms.size(); ++k) {
                if (found[k] == assignments_.size() && terms[k].package == a.term.package &&
                    it->second.satisfies(terms[k])) {
                    found[k] = i;
                }
            }
        }
        return found;
    }

    Resolved resolve_conflict(IncompatId id) {
        bool learned_new = false;
        while (true) {
            const auto& terms = incompats_[id].terms;
            if (terms.empty() || (terms.size() == 1 && terms[0].positive && terms[0].package == kRoot)) {
                return {true, id};
            }

            const auto found = satisfier_indices(terms);
            const auto k = static_cast<std::size_t>(std::ranges::max_element(found) - found.begin());
            const std::size_t satisfier_index = found[k];
            if (satisfier_index >= assignments_.size()) {
                return {true, id}; // unreachable: only satisfied incompatibilities get here
            }
            const Assignment satisfier = assignments_[satisfier_index];
            const Term term = terms[k];

            // The latest assignment, other than the satisfier, needed to satisfy the incompatibility.
            std::optional<std::size_t> previous;
            for (std::size_t j = 0; j < terms.size(); ++j) {
                if (j != k) {
                    previous = std::max(previous.value_or(0), found[j]);
                }
            }
            const bool satisfier_alone = satisfier.term.satisfies(term);
            if (!satisfier_alone) {
                Term acc = Term::any(term.package);
                for (std::size_t i = 0; i < satisfier_index; ++i) {
                    if (assignments_[i].term.package != term.package) {
                        continue;
                    }
                    acc = acc.intersect(assignments_[i].term);
                    if (acc.intersect(satisfier.term).satisfies(term)) {
                        previous = std::max(previous.value_or(0), i);
                        break;
                    }
                }
            }
            // Never backjump past the root decision (level 1).
            const std::uint32_t previous_level = std::max(previous ? assignments_[*previous].level : 1U, 1U);

            if (!satisfier.cause || previous_level != satisfier.level) {
                if (learned_new) {
                    index(id);
                }
                backtrack(previous_level);
                return {false, id};
            }

            // Merge with the satisfier's cause: this derives a more general incompatibility.
            std::vector<Term> prior;
            for (const auto& t : terms) {
                if (t.package != term.package) {
                    prior.push_back(t);
                }
            }
            for (const auto& t : incompats_[*satisfier.cause].terms) {
                if (t.package != term.package) {
                    prior.push_back(t);
                }
            }
            if (!satisfier_alone) {
                prior.push_back(satisfier.term.difference(term).negate());
            }
            id = store({normalize_terms(std::move(prior)), Incompatibility::Derived{id, *satisfier.cause}});
            learned_new = true;
        }
    }

    // --- decision making --------------------------------------------------

    Result<const std::vector<Version>*> versions(PackageId package) {
        if (auto it = version_cache_.find(package); it != version_cache_.end()) {
            return &it->second;
        }
        if (package == kRoot) {
            return &version_cache_.emplace(package, std::vector<Version>{root_version_}).first->second;
        }
        return provider_.versions(package).transform([&](std::vector<Version> list) {
            std::ranges::sort(list, std::greater<>{});
            return &version_cache_.insert_or_assign(package, std::move(list)).first->second;
        });
    }

    /// The versions of `package` around `version` (in `all`, newest first) that have
    /// the same requirement on `dep.package`, as one set. This lets error messages
    /// say "foo >=1.0.0, <1.4.0 depends on ..." instead of listing every version.
    VersionSet sharing_range(PackageId package, const std::vector<Version>& all, const Version& version,
                             const Requirement& dep) {
        const auto pos = static_cast<std::size_t>(std::ranges::find(all, version) - all.begin());
        if (pos == all.size()) {
            return VersionSet::exact(version);
        }
        // A neighbor whose metadata cannot be read simply ends the range; the error
        // surfaces if that version is ever chosen.
        const auto same = [&](std::size_t i) {
            auto reqs = provider_.dependencies(package, all[i]);
            return reqs && std::ranges::any_of(*reqs, [&](const Requirement& r) {
                       return r.package == dep.package && r.versions == dep.versions && r.when == dep.when &&
                              r.origin == dep.origin;
                   });
        };
        std::size_t newest = pos; // index of the newest version with the same requirement
        while (newest > 0 && same(newest - 1)) {
            --newest;
        }
        std::size_t oldest = pos;
        while (oldest + 1 < all.size() && same(oldest + 1)) {
            ++oldest;
        }
        // Only candidates can ever be selected, so the range may extend up to the next
        // candidate (or to infinity at the ends) without changing its meaning.
        const Version lo = oldest + 1 == all.size() ? Version::lowest() : all[oldest];
        const std::optional<Version> hi = newest == 0 ? std::nullopt : std::optional{all[newest - 1]};
        return VersionSet::between(lo, hi);
    }

    /// Adds the dependency incompatibilities of package@version; returns their ids.
    Result<std::vector<IncompatId>> add_dependencies(PackageId package, const Version& version,
                                                     const std::vector<Version>& all) {
        const auto key = std::pair{package, version.to_string()};
        if (expanded_.contains(key)) {
            std::vector<IncompatId> existing;
            for (const auto id : by_package_[package]) {
                const auto& inc = incompats_[id];
                if (std::holds_alternative<Incompatibility::FromDependency>(inc.cause) &&
                    inc.terms.front().package == package && inc.terms.front().set.contains(version)) {
                    existing.push_back(id);
                }
            }
            return existing;
        }
        auto deps = provider_.dependencies(package, version);
        if (!deps) {
            return forward_error(deps);
        }
        expanded_.insert(key);
        std::vector<IncompatId> added;
        for (const auto& dep : *deps) {
            if (dep.package == package) {
                added.push_back(add({{Term{package, true, VersionSet::exact(version)}},
                                     Incompatibility::Unavailable{"it depends on itself"}}));
                continue;
            }
            const auto range = package == kRoot ? VersionSet::full() : sharing_range(package, all, version, dep);
            if (dep.when) {
                // {package ∈ range, when selected, dep ∉ versions}: never forces `when` in.
                added.push_back(add({{Term{package, true, range}, Term{*dep.when, true, VersionSet::full()},
                                      Term{dep.package, false, dep.versions}},
                                     Incompatibility::FromDependency{dep.origin}}));
                continue;
            }
            added.push_back(add({{Term{package, true, range}, Term{dep.package, false, dep.versions}},
                                 Incompatibility::FromDependency{dep.origin}}));
        }
        return added;
    }

    /// Decides the next package. Returns nullopt when every package is decided.
    Result<std::optional<PackageId>> choose_package_version() {
        // Undecided packages that must be selected, in the order they were first constrained.
        std::vector<PackageId> pending;
        for (const auto& a : assignments_) {
            const PackageId p = a.term.package;
            if (!decisions_.contains(p) && accumulated(p).positive && !std::ranges::contains(pending, p)) {
                pending.push_back(p);
            }
        }
        if (pending.empty()) {
            return std::optional<PackageId>{};
        }

        // Fail first: the package with the fewest allowed versions.
        PackageId package = pending.front();
        std::vector<Version> allowed;
        std::optional<std::size_t> best;
        for (const PackageId p : pending) {
            auto all = versions(p);
            if (!all) {
                return forward_error(all);
            }
            std::vector<Version> matching;
            const VersionSet& set = accumulated(p).set;
            std::ranges::copy_if(**all, std::back_inserter(matching), [&](const Version& v) { return set.contains(v); });
            if (!best || matching.size() < *best) {
                best = matching.size();
                package = p;
                allowed = std::move(matching);
            }
        }

        if (allowed.empty()) {
            add({{Term{package, true, accumulated(package).set}}, Incompatibility::NoVersions{}});
            return std::optional{package};
        }

        Version version = provider_.prefer_lowest() ? allowed.back() : allowed.front();
        const auto preferred = provider_.preferred(package);
        if (auto it =
                std::ranges::find_if(preferred, [&](const Version& v) { return std::ranges::contains(allowed, v); });
            it != preferred.end()) {
            version = *it;
        } else {
            std::vector<Version> order = allowed;
            if (provider_.prefer_lowest()) {
                std::ranges::reverse(order);
            }
            if (auto chosen = provider_.choose(package, order); chosen && std::ranges::contains(allowed, *chosen)) {
                version = *chosen;
            }
        }

        auto all = versions(package);
        if (!all) {
            return forward_error(all);
        }
        auto deps = add_dependencies(package, version, **all);
        if (!deps) {
            return forward_error(deps);
        }
        // If a dependency is already ruled out, deciding this version would be an
        // immediate conflict; let propagation derive that instead.
        const bool conflict = std::ranges::any_of(*deps, [&](IncompatId id) {
            return std::ranges::all_of(incompats_[id].terms, [&](const Term& t) {
                return t.package == package || accumulated(t.package).satisfies(t);
            });
        });
        if (!conflict) {
            decide(package, version);
        }
        return std::optional{package};
    }
};

} // namespace

Result<SolveOutcome> solve(DependencyProvider& provider, const Version& root_version) {
    return Solver{provider, root_version}.run();
}

} // namespace cx::solver
