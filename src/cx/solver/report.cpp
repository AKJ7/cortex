#include "cx/solver/report.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <set>

namespace cx::solver {
namespace {

/// "foo", "foo 1.2.3" or "foo >=1.0.0, <2.0.0". The root is shown by name only.
std::string package_set(const Term& term, const DependencyProvider& p) {
    const auto name = p.name(term.package);
    if (term.package == kRoot || term.set.is_full()) {
        return name;
    }
    return std::format("{} {}", name, term.set.to_string());
}

/// Like package_set, but says "every version of foo" for an unrestricted non-root term.
std::string subject(const Term& term, const DependencyProvider& p) {
    if (term.package != kRoot && term.set.is_full()) {
        return "every version of " + p.name(term.package);
    }
    return package_set(term, p);
}

std::string dependency_target(const Term& negative, const DependencyProvider& p) {
    return package_set(Term{negative.package, true, negative.set}, p);
}

bool is_dependency(const Incompatibility& inc) {
    return std::holds_alternative<Incompatibility::FromDependency>(inc.cause) && inc.terms.size() == 2;
}

/// " (`[resolver.overrides] spdlog` in cx.toml)" for a requirement an override replaced, else "".
std::string origin_of(const Incompatibility& inc) {
    const auto* dep = std::get_if<Incompatibility::FromDependency>(&inc.cause);
    return dep != nullptr && !dep->origin.empty() ? std::format(" (set by {})", dep->origin) : std::string{};
}

const Incompatibility::Derived& derived(const Incompatibility& inc) {
    return std::get<Incompatibility::Derived>(inc.cause);
}

class Reporter {
public:
    Reporter(const std::vector<Incompatibility>& incompats, const DependencyProvider& provider)
        : inc_(incompats), p_(provider) {}

    std::string run(IncompatId root) {
        root_ = root;
        count_references(root);
        if (inc_[root].is_derived()) {
            visit(root, false);
        } else {
            write(root, std::format("Because {}, version solving failed.", describe(inc_[root], p_)), false);
        }
        return render();
    }

private:
    const std::vector<Incompatibility>& inc_;
    const DependencyProvider& p_;
    IncompatId root_ = 0;
    std::map<IncompatId, int> references_;
    std::map<IncompatId, int> line_numbers_;
    std::vector<std::pair<std::string, std::optional<int>>> lines_;
    std::set<PackageId> external_packages_;

    void count_references(IncompatId id) {
        const auto& inc = inc_[id];
        if (!inc.is_derived()) {
            for (const auto& t : inc.terms) {
                external_packages_.insert(t.package);
            }
            return;
        }
        for (const IncompatId cause : {derived(inc).conflict, derived(inc).other}) {
            if (++references_[cause] == 1) {
                count_references(cause);
            }
        }
    }

    [[nodiscard]] std::string str(IncompatId id) const { return describe(inc_[id], p_); }

    /// How many derived incompatibilities use `id` as a cause.
    [[nodiscard]] int references(IncompatId id) const {
        auto it = references_.find(id);
        return it == references_.end() ? 0 : it->second;
    }

    [[nodiscard]] bool is_derived(IncompatId id) const { return inc_[id].is_derived(); }

    /// Joins two external incompatibilities, merging them into one clause when they chain.
    [[nodiscard]] std::string and_string(IncompatId a, IncompatId b, std::optional<int> a_line = std::nullopt,
                                         std::optional<int> b_line = std::nullopt) const {
        const auto& x = inc_[a];
        const auto& y = inc_[b];
        const auto line = [](std::optional<int> n) { return n ? std::format(" ({})", *n) : std::string{}; };
        // Overridden requirements keep their own sentences, which say where they come from.
        if (is_dependency(x) && is_dependency(y) && !a_line && !b_line && origin_of(x).empty() &&
            origin_of(y).empty()) {
            // "foo depends on bar ^2 which depends on baz ^3"
            for (const auto& [first, second] : std::array{std::pair{&x, &y}, std::pair{&y, &x}}) {
                const Term& dependent = second->terms[0];
                const Term& through = first->terms[1];
                if (through.package == dependent.package &&
                    Term{through.package, true, through.set}.satisfies(dependent)) {
                    return std::format("{} depends on {} which depends on {}", subject(first->terms[0], p_),
                                       dependency_target(through, p_), dependency_target(second->terms[1], p_));
                }
            }
            // "root depends on both foo ^1 and bar ^2"
            if (x.terms[0] == y.terms[0]) {
                return std::format("{} depends on both {} and {}", subject(x.terms[0], p_),
                                   dependency_target(x.terms[1], p_), dependency_target(y.terms[1], p_));
            }
        }
        return std::format("{}{} and {}{}", str(a), line(a_line), str(b), line(b_line));
    }

    void write(IncompatId id, std::string message, bool numbered) {
        if (numbered) {
            const int n = static_cast<int>(line_numbers_.size()) + 1;
            line_numbers_[id] = n;
            lines_.emplace_back(std::move(message), n);
        } else {
            lines_.emplace_back(std::move(message), std::nullopt);
        }
    }

    [[nodiscard]] std::optional<int> line_of(IncompatId id) const {
        auto it = line_numbers_.find(id);
        return it == line_numbers_.end() ? std::nullopt : std::optional{it->second};
    }

    /// Both causes are external, so the whole derivation fits on one line.
    [[nodiscard]] bool single_line(IncompatId id) const {
        const auto& d = derived(inc_[id]);
        return !is_derived(d.conflict) && !is_derived(d.other);
    }

    /// A derived incompatibility with exactly one derived cause that has no line number
    /// yet can be folded into the sentence that uses it.
    [[nodiscard]] bool collapsible(IncompatId id) const {
        if (references(id) > 1) {
            return false;
        }
        const auto& d = derived(inc_[id]);
        if (is_derived(d.conflict) == is_derived(d.other)) {
            return false;
        }
        const IncompatId complex = is_derived(d.conflict) ? d.conflict : d.other;
        return !line_numbers_.contains(complex);
    }

    void visit(IncompatId id, bool conclusion) {
        const bool numbered = conclusion || references(id) > 1;
        const std::string conjunction = conclusion || id == root_ ? "So," : "And";
        const auto& d = derived(inc_[id]);
        const IncompatId conflict = d.conflict;
        const IncompatId other = d.other;
        const std::string result = str(id);

        if (is_derived(conflict) && is_derived(other)) {
            const auto conflict_line = line_of(conflict);
            const auto other_line = line_of(other);
            if (conflict_line && other_line) {
                write(id,
                      std::format("Because {} ({}) and {} ({}), {}.", str(conflict), *conflict_line, str(other),
                                  *other_line, result),
                      numbered);
            } else if (conflict_line || other_line) {
                const IncompatId with_line = conflict_line ? conflict : other;
                const IncompatId without_line = conflict_line ? other : conflict;
                visit(without_line, false);
                write(id,
                      std::format("{} because {} ({}), {}.", conjunction, str(with_line), *line_of(with_line), result),
                      numbered);
            } else if (single_line(conflict) || single_line(other)) {
                const IncompatId first = single_line(other) ? conflict : other;
                const IncompatId second = single_line(other) ? other : conflict;
                visit(first, false);
                visit(second, false);
                write(id, std::format("Thus, {}.", result), numbered);
            } else {
                visit(conflict, true);
                lines_.emplace_back("", std::nullopt);
                visit(other, false);
                write(id,
                      std::format("{} because {} ({}), {}.", conjunction, str(conflict), *line_of(conflict), result),
                      numbered);
            }
            return;
        }

        if (is_derived(conflict) || is_derived(other)) {
            const IncompatId der = is_derived(conflict) ? conflict : other;
            const IncompatId ext = is_derived(conflict) ? other : conflict;
            if (const auto der_line = line_of(der)) {
                write(id, std::format("Because {}, {}.", and_string(ext, der, std::nullopt, der_line), result),
                      numbered);
            } else if (collapsible(der)) {
                const auto& dd = derived(inc_[der]);
                const IncompatId collapsed_der = is_derived(dd.conflict) ? dd.conflict : dd.other;
                const IncompatId collapsed_ext = is_derived(dd.conflict) ? dd.other : dd.conflict;
                visit(collapsed_der, false);
                write(id, std::format("{} because {}, {}.", conjunction, and_string(collapsed_ext, ext), result),
                      numbered);
            } else {
                visit(der, false);
                write(id, std::format("{} because {}, {}.", conjunction, str(ext), result), numbered);
            }
            return;
        }

        write(id, std::format("Because {}, {}.", and_string(conflict, other), result), numbered);
    }

    [[nodiscard]] std::string render() const {
        std::size_t width = 0;
        for (const auto& [_, number] : lines_) {
            if (number) {
                width = std::max(width, std::format("({}) ", *number).size());
            }
        }
        std::string out;
        for (const auto& [message, number] : lines_) {
            if (message.empty()) {
                out += '\n';
                continue;
            }
            const std::string prefix = number ? std::format("({}) ", *number) : std::string{};
            out += prefix + std::string(width - prefix.size(), ' ') + message + '\n';
        }
        std::set<std::string> notes;
        for (const auto package : external_packages_) {
            if (auto note = p_.note(package)) {
                notes.insert(*note);
            }
        }
        for (const auto& note : notes) {
            out += "\nnote: " + note;
        }
        while (!out.empty() && out.back() == '\n') {
            out.pop_back();
        }
        return out;
    }
};

} // namespace

std::string describe(const Incompatibility& inc, const DependencyProvider& p) {
    const auto& terms = inc.terms;
    if (std::holds_alternative<Incompatibility::Root>(inc.cause)) {
        return std::format("{} is the package being built", p.name(kRoot));
    }
    if (is_dependency(inc)) {
        return std::format("{} depends on {}{}", subject(terms[0], p), dependency_target(terms[1], p), origin_of(inc));
    }
    if (const auto* constrained = std::get_if<Incompatibility::Constrained>(&inc.cause);
        constrained != nullptr && terms.size() == 1) {
        // Said by what the constraint allows: its complement reads badly for exact versions.
        return std::format("{} allows only {}", constrained->origin,
                           package_set(Term{terms[0].package, true, terms[0].set.complement()}, p));
    }
    // A conditional dependency (`dep?/feature`): {p ∈ S, q selected, r ∉ R}.
    if (std::holds_alternative<Incompatibility::FromDependency>(inc.cause) && terms.size() == 3 &&
        terms[0].positive && terms[1].positive && !terms[2].positive) {
        return std::format("{} depends on {} when {} is used{}", subject(terms[0], p), dependency_target(terms[2], p),
                           p.name(terms[1].package), origin_of(inc));
    }
    if (std::holds_alternative<Incompatibility::NoVersions>(inc.cause) && terms.size() == 1) {
        if (terms[0].set.is_full()) {
            return std::format("there are no versions of {}", p.name(terms[0].package));
        }
        return std::format("no versions of {} match {}", p.name(terms[0].package), terms[0].set.to_string());
    }
    if (const auto* unavailable = std::get_if<Incompatibility::Unavailable>(&inc.cause); unavailable && !terms.empty()) {
        return std::format("{} cannot be used: {}", package_set(terms[0], p), unavailable->reason);
    }

    // Derived (or degenerate) incompatibilities.
    if (terms.empty() || (terms.size() == 1 && terms[0].positive && terms[0].package == kRoot)) {
        return "version solving failed";
    }
    if (terms.size() == 1) {
        return terms[0].positive ? std::format("{} is forbidden", subject(terms[0], p))
                                 : std::format("{} is required", dependency_target(terms[0], p));
    }
    if (terms.size() == 2) {
        const Term& a = terms[0];
        const Term& b = terms[1];
        if (a.positive != b.positive) {
            const Term& pos = a.positive ? a : b;
            const Term& neg = a.positive ? b : a;
            return std::format("{} requires {}", subject(pos, p), dependency_target(neg, p));
        }
        if (a.positive) {
            return std::format("{} is incompatible with {}", subject(a, p), subject(b, p));
        }
        return std::format("either {} or {} is required", dependency_target(a, p), dependency_target(b, p));
    }
    std::vector<std::string> positive;
    std::vector<std::string> negative;
    for (const auto& t : terms) {
        (t.positive ? positive : negative).push_back(t.positive ? subject(t, p) : dependency_target(t, p));
    }
    const auto join = [](const std::vector<std::string>& items, std::string_view sep) {
        std::string out;
        for (const auto& item : items) {
            out += (out.empty() ? "" : std::string{sep}) + item;
        }
        return out;
    };
    if (negative.empty()) {
        return std::format("{} are incompatible", join(positive, ", "));
    }
    if (positive.empty()) {
        return std::format("one of {} is required", join(negative, ", "));
    }
    return std::format("if {} then {} is required", join(positive, " and "), join(negative, " or "));
}

std::string explain(const std::vector<Incompatibility>& incompatibilities, IncompatId root,
                    const DependencyProvider& provider) {
    return Reporter{incompatibilities, provider}.run(root);
}

} // namespace cx::solver
