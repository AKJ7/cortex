/**
 * @file test_solver.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for the PubGrub solver: scenarios, failure reports and a randomized exhaustive check.
 */
#include "test.hpp"

#include "cx/solver/pubgrub.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <random>

using namespace cx;
using namespace cx::solver;

namespace {

Version v(std::string_view text) {
    auto parsed = Version::parse(text);
    return parsed ? *parsed : Version{999, 999, 999, {}, {}};
}

/// An in-memory registry.
class TestProvider final : public DependencyProvider {
public:
    TestProvider() { names_.emplace_back("root"); }

    PackageId id(const std::string& name) {
        auto it = std::ranges::find(names_, name);
        if (it != names_.end()) {
            return static_cast<PackageId>(it - names_.begin());
        }
        names_.push_back(name);
        return static_cast<PackageId>(names_.size() - 1);
    }

    /// add("foo", "1.0.0", {{"bar", "^1.0.0"}}); use "root" for the root's dependencies.
    void add(const std::string& name, std::string_view version,
             std::vector<std::pair<std::string, std::string>> deps = {}) {
        std::vector<Requirement> reqs;
        for (const auto& [dep, req] : deps) {
            auto set = VersionSet::parse_requirement(req);
            reqs.push_back({id(dep), set ? *set : VersionSet::empty()});
        }
        packages_[id(name)][v(version)] = std::move(reqs);
    }

    void prefer(const std::string& name, std::string_view version) { preferred_[id(name)] = {v(version)}; }
    /// Another preferred version, tried after the earlier ones (a lockfile merge's other side).
    void prefer_also(const std::string& name, std::string_view version) { preferred_[id(name)].push_back(v(version)); }
    void set_lowest(bool lowest) { lowest_ = lowest; }

    Result<std::vector<Version>> versions(PackageId package) override {
        std::vector<Version> out;
        for (const auto& [version, _] : packages_[package]) {
            out.push_back(version);
        }
        std::ranges::reverse(out);
        return out;
    }

    Result<std::vector<Requirement>> dependencies(PackageId package, const Version& version) override {
        if (package == kRoot) {
            return overridden(packages_[kRoot].begin()->second);
        }
        auto it = packages_[package].find(version);
        if (it == packages_[package].end()) {
            return fail("no such version");
        }
        return overridden(it->second);
    }

    /// `[resolver.constraints]`: versions of `name` outside `req` are never chosen.
    void constrain(const std::string& name, std::string_view req, std::string origin) {
        auto set = VersionSet::parse_requirement(req);
        constraints_[id(name)].push_back({set ? *set : VersionSet::empty(), std::move(origin)});
    }

    /// `[resolver.overrides]`: every requirement on `name` becomes `req`.
    void override_requirement(const std::string& name, std::string_view req, std::string origin) {
        auto set = VersionSet::parse_requirement(req);
        overrides_[id(name)] = {set ? *set : VersionSet::empty(), std::move(origin)};
    }

    [[nodiscard]] std::vector<Constraint> constraints(PackageId package) const override {
        const auto it = constraints_.find(package);
        return it == constraints_.end() ? std::vector<Constraint>{} : it->second;
    }

    /// Whether a selected version passes every constraint on its package.
    [[nodiscard]] bool allowed(PackageId package, const Version& version) const {
        return std::ranges::all_of(constraints(package),
                                   [&](const Constraint& c) { return c.allowed.contains(version); });
    }

    [[nodiscard]] std::vector<Requirement> overridden(std::vector<Requirement> reqs) const {
        for (auto& r : reqs) {
            if (const auto it = overrides_.find(r.package); it != overrides_.end()) {
                r.versions = it->second.allowed;
                r.origin = it->second.origin;
            }
        }
        return reqs;
    }

    std::vector<Version> preferred(PackageId package) override {
        auto it = preferred_.find(package);
        return it == preferred_.end() ? std::vector<Version>{} : it->second;
    }

    /// Versions `choose` skips, as a provider does for ones that need a newer standard.
    void avoid(const std::string& name, std::string_view version) { avoided_[id(name)].push_back(v(version)); }

    std::optional<Version> choose(PackageId package, const std::vector<Version>& allowed) override {
        auto it = avoided_.find(package);
        if (it == avoided_.end()) {
            return std::nullopt;
        }
        for (const auto& version : allowed) {
            if (!std::ranges::contains(it->second, version)) {
                return version;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] bool prefer_lowest() const override { return lowest_; }
    [[nodiscard]] std::string name(PackageId package) const override { return names_[package]; }

    /// name -> version map of a solution, without the root.
    std::map<std::string, std::string> named(const Solution& s) const {
        std::map<std::string, std::string> out;
        for (const auto& [package, version] : s.versions) {
            if (package != kRoot) {
                out[names_[package]] = version.to_string();
            }
        }
        return out;
    }

    std::map<PackageId, std::map<Version, std::vector<Requirement>>> packages_;

private:
    std::vector<std::string> names_;
    std::map<PackageId, std::vector<Version>> preferred_;
    std::map<PackageId, std::vector<Version>> avoided_;
    std::map<PackageId, std::vector<Constraint>> constraints_;
    std::map<PackageId, Constraint> overrides_;
    bool lowest_ = false;
};

/// Solves and returns the solution as name -> version, or {"<failure>": report}.
std::map<std::string, std::string> run(TestProvider& provider) {
    auto outcome = solve(provider, v("1.0.0"));
    if (!outcome) {
        return {{"<error>", outcome.error().message()}};
    }
    if (const auto* failure = std::get_if<NoSolution>(&*outcome)) {
        return {{"<failure>", failure->report}};
    }
    return provider.named(std::get<Solution>(*outcome));
}

using Map = std::map<std::string, std::string>;

} // namespace

// Scenarios from the PubGrub documentation (pub's solver.md).

TEST_CASE("solver: no conflicts") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^1.0.0"}});
    p.add("foo", "1.0.0", {{"bar", "^1.0.0"}});
    p.add("bar", "1.0.0");
    p.add("bar", "2.0.0");
    CHECK(run(p) == Map{{"foo", "1.0.0"}, {"bar", "1.0.0"}});
}

TEST_CASE("solver: avoiding conflict during decision making") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^1.0.0"}, {"bar", "^1.0.0"}});
    p.add("foo", "1.1.0", {{"bar", "^2.0.0"}});
    p.add("foo", "1.0.0");
    p.add("bar", "1.0.0");
    p.add("bar", "1.1.0");
    p.add("bar", "2.0.0");
    CHECK(run(p) == Map{{"foo", "1.0.0"}, {"bar", "1.1.0"}});
}

TEST_CASE("solver: performing conflict resolution") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", ">=1.0.0"}});
    p.add("foo", "2.0.0", {{"bar", "^1.0.0"}});
    p.add("foo", "1.0.0");
    p.add("bar", "1.0.0", {{"foo", "^1.0.0"}});
    CHECK(run(p) == Map{{"foo", "1.0.0"}});
}

TEST_CASE("solver: conflict resolution with a partial satisfier") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^1.0.0"}, {"target", "^2.0.0"}});
    p.add("foo", "1.1.0", {{"left", "^1.0.0"}, {"right", "^1.0.0"}});
    p.add("foo", "1.0.0");
    p.add("left", "1.0.0", {{"shared", ">=1.0.0"}});
    p.add("right", "1.0.0", {{"shared", "<2.0.0"}});
    p.add("shared", "2.0.0");
    p.add("shared", "1.0.0", {{"target", "^1.0.0"}});
    p.add("target", "2.0.0");
    p.add("target", "1.0.0");
    CHECK(run(p) == Map{{"foo", "1.0.0"}, {"target", "2.0.0"}});
}

TEST_CASE("solver: linear error reporting") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^1.0.0"}, {"baz", "^1.0.0"}});
    p.add("foo", "1.0.0", {{"bar", "^2.0.0"}});
    p.add("bar", "2.0.0", {{"baz", "^3.0.0"}});
    p.add("baz", "1.0.0");
    p.add("baz", "3.0.0");
    auto result = run(p);
    REQUIRE(result.contains("<failure>"));
    CHECK_EQ(result["<failure>"],
             "Because every version of foo depends on bar ^2.0.0 which depends on baz ^3.0.0, every version of "
             "foo requires baz ^3.0.0.\n"
             "So, because root depends on both foo ^1.0.0 and baz ^1.0.0, version solving failed.");
}

TEST_CASE("solver: branching error reporting") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^1.0.0"}});
    p.add("foo", "1.0.0", {{"a", "^1.0.0"}, {"b", "^1.0.0"}});
    p.add("foo", "1.1.0", {{"x", "^1.0.0"}, {"y", "^1.0.0"}});
    p.add("a", "1.0.0", {{"b", "^2.0.0"}});
    p.add("b", "1.0.0");
    p.add("b", "2.0.0");
    p.add("x", "1.0.0", {{"y", "^2.0.0"}});
    p.add("y", "1.0.0");
    p.add("y", "2.0.0");
    auto result = run(p);
    REQUIRE(result.contains("<failure>"));
    // The same shape as the example in the PubGrub documentation: two branches,
    // with the shared conclusion numbered and referenced.
    CHECK_EQ(result["<failure>"],
             "    Because foo <1.1.0 depends on a ^1.0.0 which depends on b ^2.0.0, foo <1.1.0 requires b ^2.0.0.\n"
             "(1) So, because foo <1.1.0 depends on b ^1.0.0, foo <1.1.0 is forbidden.\n"
             "\n"
             "    Because foo >=1.1.0 depends on x ^1.0.0 which depends on y ^2.0.0, foo >=1.1.0 requires y ^2.0.0.\n"
             "    And because foo >=1.1.0 depends on y ^1.0.0, foo >=1.1.0 is forbidden.\n"
             "    And because foo <1.1.0 is forbidden (1), every version of foo is forbidden.\n"
             "    So, because root depends on foo ^1.0.0, version solving failed.");
}

TEST_CASE("solver: prefers the locked version, then the newest") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^1.0.0"}});
    p.add("foo", "1.0.0");
    p.add("foo", "1.1.0");
    p.add("foo", "1.2.0");
    CHECK(run(p) == Map{{"foo", "1.2.0"}});
    p.prefer("foo", "1.1.0");
    CHECK(run(p) == Map{{"foo", "1.1.0"}});
    p.prefer("foo", "3.0.0"); // not allowed: ignored
    CHECK(run(p) == Map{{"foo", "1.2.0"}});
    p.set_lowest(true);
    CHECK(run(p) == Map{{"foo", "1.0.0"}});
}

TEST_CASE("solver: preferred versions are tried in order (lockfile merges)") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^1.0.0"}, {"bar", "^1.0.0"}});
    p.add("foo", "1.0.0");
    p.add("foo", "1.1.0");
    p.add("foo", "1.2.0", {{"bar", "^2.0.0"}});
    p.add("foo", "1.3.0");
    p.add("bar", "1.0.0");
    p.add("bar", "1.1.0");
    p.prefer("bar", "1.1.0");
    // The first preferred version of foo can't be used with bar ^1; the second one can.
    p.prefer("foo", "1.2.0");
    p.prefer_also("foo", "1.1.0");
    CHECK(run(p) == Map{{"foo", "1.1.0"}, {"bar", "1.1.0"}});
    // A preferred version that isn't allowed is skipped for the next one.
    p.prefer("foo", "3.0.0");
    p.prefer_also("foo", "1.0.0");
    CHECK(run(p) == Map{{"foo", "1.0.0"}, {"bar", "1.1.0"}});
}

TEST_CASE("solver: missing packages and versions") {
    TestProvider p;
    p.add("root", "1.0.0", {{"foo", "^2.0.0"}});
    p.add("foo", "1.0.0");
    auto result = run(p);
    REQUIRE(result.contains("<failure>"));
    CHECK(result["<failure>"].find("no versions of foo match ^2.0.0") != std::string::npos);

    TestProvider q;
    q.add("root", "1.0.0", {{"ghost", "*"}});
    auto missing = run(q);
    REQUIRE(missing.contains("<failure>"));
    CHECK(missing["<failure>"].find("there are no versions of ghost") != std::string::npos);
}

TEST_CASE("solver: dependency cycles between versions are fine") {
    TestProvider p;
    p.add("root", "1.0.0", {{"a", "*"}});
    p.add("a", "1.0.0", {{"b", "*"}});
    p.add("b", "1.0.0", {{"a", "*"}});
    CHECK(run(p) == Map{{"a", "1.0.0"}, {"b", "1.0.0"}});
}

TEST_CASE("solver: provider errors abort the solve") {
    class Failing final : public DependencyProvider {
    public:
        Result<std::vector<Version>> versions(PackageId) override { return fail("network is down"); }
        Result<std::vector<Requirement>> dependencies(PackageId package, const Version&) override {
            if (package == kRoot) {
                return std::vector<Requirement>{{1, VersionSet::full()}};
            }
            return std::vector<Requirement>{};
        }
        std::vector<Version> preferred(PackageId) override { return {}; }
        [[nodiscard]] std::string name(PackageId package) const override { return package == 0 ? "root" : "x"; }
    } provider;
    const auto outcome = solve(provider, v("1.0.0"));
    REQUIRE(!outcome);
    CHECK_EQ(outcome.error().message(), "network is down");
}

TEST_CASE("solver: random registries agree with exhaustive search") {
    std::mt19937 rng{2024};
    const std::vector<std::string> names{"a", "b", "c", "d"};
    const std::vector<std::string> requirements{"*", "^1.0.0", "^2.0.0", ">=1.1.0", "<2.0.0", "=1.0.0", "^3.0.0"};
    const std::vector<std::string> versions{"1.0.0", "1.1.0", "2.0.0"};

    for (int round = 0; round < 300; ++round) {
        TestProvider p;
        std::vector<std::pair<std::string, std::string>> root_deps;
        for (const auto& n : names) {
            if (rng() % 2 == 0) {
                root_deps.emplace_back(n, requirements[rng() % requirements.size()]);
            }
        }
        p.add("root", "1.0.0", root_deps);
        // Constraints narrow packages without making them dependencies.
        for (const auto& n : names) {
            if (rng() % 4 == 0) {
                p.constrain(n, requirements[rng() % requirements.size()], "a constraint");
            }
        }
        for (const auto& n : names) {
            for (const auto& ver : versions) {
                if (rng() % 4 == 0) {
                    continue; // this version does not exist
                }
                std::vector<std::pair<std::string, std::string>> deps;
                for (const auto& d : names) {
                    if (d != n && rng() % 3 == 0) {
                        deps.emplace_back(d, requirements[rng() % requirements.size()]);
                    }
                }
                p.add(n, ver, deps);
            }
        }

        auto outcome = solve(p, v("1.0.0"));
        REQUIRE_OK(outcome);

        // A selection is valid if every selected package's requirements are met.
        const auto valid = [&](const std::map<PackageId, Version>& sel) {
            for (const auto& [package, version] : sel) {
                if (!p.allowed(package, version)) {
                    return false;
                }
                const auto& reqs = package == kRoot ? p.packages_[kRoot].begin()->second : p.packages_[package][version];
                for (const auto& r : reqs) {
                    auto it = sel.find(r.package);
                    if (it == sel.end() || !r.versions.contains(it->second)) {
                        return false;
                    }
                }
            }
            return true;
        };

        if (const auto* solution = std::get_if<Solution>(&*outcome)) {
            if (!valid(solution->versions)) {
                CHECK(std::format("round {}: solver returned an invalid solution", round).empty());
            }
            continue;
        }

        // No solution: confirm by trying every combination (each package absent or one version).
        bool exists = false;
        std::map<PackageId, Version> sel{{kRoot, v("1.0.0")}};
        std::vector<PackageId> ids;
        for (const auto& n : names) {
            ids.push_back(p.id(n));
        }
        std::function<void(std::size_t)> search = [&](std::size_t i) {
            if (exists) {
                return;
            }
            if (i == ids.size()) {
                exists = valid(sel);
                return;
            }
            search(i + 1); // absent
            for (const auto& [version, _] : p.packages_[ids[i]]) {
                sel[ids[i]] = version;
                search(i + 1);
                sel.erase(ids[i]);
            }
        };
        search(0);
        if (exists) {
            CHECK(std::format("round {}: solver found no solution, but one exists:\n{}", round,
                              std::get<NoSolution>(*outcome).report)
                      .empty());
        }
    }
}

// `[resolver.constraints]`, `[resolver.overrides]` and `cx update --precise`.

TEST_CASE("solver: a constraint raises a transitive dependency's floor without adding it") {
    TestProvider p;
    p.add("root", "1.0.0", {{"app", "^1.0.0"}});
    p.add("app", "1.0.0", {{"zlib", "^1.0.0"}});
    p.add("zlib", "1.3.0");
    p.add("zlib", "1.3.1");
    p.prefer("zlib", "1.3.0"); // locked
    p.constrain("zlib", ">=1.3.1", "`[resolver.constraints] zlib` in cx.toml");
    p.constrain("unused", "^1.0.0", "`[resolver.constraints] unused` in cx.toml");
    p.add("unused", "1.0.0");
    CHECK(run(p) == Map{{"app", "1.0.0"}, {"zlib", "1.3.1"}});
}

TEST_CASE("solver: a constraint that removes the only version is the reported cause") {
    TestProvider p;
    p.add("root", "1.0.0", {{"app", "^1.0.0"}});
    p.add("app", "1.0.0", {{"zlib", "^1.0.0"}});
    p.add("zlib", "1.3.0");
    p.constrain("zlib", ">=1.3.1", "`[resolver.constraints] zlib` in cx.toml");
    auto result = run(p);
    REQUIRE(result.contains("<failure>"));
    CHECK_EQ(result["<failure>"],
             "Because no versions of zlib match ^1.3.1 and `[resolver.constraints] zlib` in cx.toml allows only "
             "zlib >=1.3.1, zlib <2.0.0 is forbidden.\n"
             "So, because root depends on app ^1.0.0 which depends on zlib ^1.0.0, version solving failed.");
}

TEST_CASE("solver: an override makes a conflict disappear") {
    TestProvider p;
    p.add("root", "1.0.0", {{"app", "^1.0.0"}, {"spdlog", "^2.0.0"}});
    p.add("app", "1.0.0", {{"spdlog", "^1.0.0"}});
    p.add("spdlog", "1.0.0");
    p.add("spdlog", "2.0.0");
    CHECK(run(p).contains("<failure>"));
    p.override_requirement("spdlog", "^2.0.0", "`[resolver.overrides] spdlog` in cx.toml");
    CHECK(run(p) == Map{{"app", "1.0.0"}, {"spdlog", "2.0.0"}});
}

TEST_CASE("solver: a failure through an override names it") {
    TestProvider p;
    p.add("root", "1.0.0", {{"app", "^1.0.0"}});
    p.add("app", "1.0.0", {{"spdlog", "^1.0.0"}});
    p.add("spdlog", "1.0.0");
    p.override_requirement("spdlog", "^2.0.0", "`[resolver.overrides] spdlog` in cx.toml");
    auto result = run(p);
    REQUIRE(result.contains("<failure>"));
    CHECK_EQ(result["<failure>"],
             "Because every version of app depends on spdlog ^2.0.0 (set by `[resolver.overrides] spdlog` in "
             "cx.toml) and no versions of spdlog match ^2.0.0, every version of app is forbidden.\n"
             "So, because root depends on app ^1.0.0, version solving failed.");
}

TEST_CASE("solver: --precise outside the requirements is explained") {
    TestProvider p;
    p.add("root", "1.0.0", {{"zlib", "^1.0.0"}});
    p.add("zlib", "1.0.0");
    p.add("zlib", "1.1.0");
    p.add("zlib", "2.0.0");
    p.prefer("zlib", "1.1.0");
    p.constrain("zlib", "=1.0.0", "`cx update zlib --precise 1.0.0`");
    CHECK(run(p) == Map{{"zlib", "1.0.0"}});

    TestProvider q;
    q.add("root", "1.0.0", {{"zlib", "^1.0.0"}});
    q.add("zlib", "1.0.0");
    q.add("zlib", "2.0.0");
    q.constrain("zlib", "=2.0.0", "`cx update zlib --precise 2.0.0`");
    auto result = run(q);
    REQUIRE(result.contains("<failure>"));
    CHECK_EQ(result["<failure>"],
             "Because `cx update zlib --precise 2.0.0` allows only zlib 2.0.0 and root depends on zlib ^1.0.0, "
             "version solving failed.");
}

// `dep?/feature`: a requirement that only applies when another package
// is selected anyway.

TEST_CASE("solver: a conditional requirement does not pull its condition in") {
    TestProvider p;
    p.add("root", "1.0.0", {{"app", "^1.0.0"}});
    p.add("app", "1.0.0");
    p.add("fmt", "1.0.0");
    p.add("fmt[serde]", "1.0.0", {{"fmt", "=1.0.0"}, {"serde", "^1.0.0"}});
    p.add("serde", "1.0.0");
    // app: "if fmt is selected, fmt[serde] is too".
    p.packages_[p.id("app")][v("1.0.0")].push_back({p.id("fmt[serde]"), VersionSet::full(), p.id("fmt")});
    CHECK(run(p) == Map{{"app", "1.0.0"}});
}

TEST_CASE("solver: a conditional requirement applies once its condition is selected") {
    TestProvider p;
    p.add("root", "1.0.0", {{"app", "^1.0.0"}, {"fmt", "^1.0.0"}});
    p.add("app", "1.0.0");
    // Only fmt 1.0.0 has the feature, so the condition forces the older version.
    p.add("fmt", "1.0.0");
    p.add("fmt", "1.1.0");
    p.add("fmt[serde]", "1.0.0", {{"fmt", "=1.0.0"}, {"serde", "^1.0.0"}});
    p.add("serde", "1.0.0");
    p.packages_[p.id("app")][v("1.0.0")].push_back({p.id("fmt[serde]"), VersionSet::full(), p.id("fmt")});
    CHECK(run(p) == Map{{"app", "1.0.0"}, {"fmt", "1.0.0"}, {"fmt[serde]", "1.0.0"}, {"serde", "1.0.0"}});
}

TEST_CASE("solver: a conditional requirement that can't hold is explained") {
    TestProvider p;
    p.add("root", "1.0.0", {{"app", "^1.0.0"}, {"fmt", "^1.0.0"}});
    p.add("app", "1.0.0");
    p.add("fmt", "1.0.0");
    p.packages_[p.id("app")][v("1.0.0")].push_back({p.id("fmt[serde]"), VersionSet::full(), p.id("fmt")});
    const auto result = run(p);
    const auto failure = result.find("<failure>");
    REQUIRE(failure != result.end());
    CHECK_EQ(failure->second,
             "Because every version of app depends on fmt[serde] when fmt is used and there are no versions of "
             "fmt[serde], every version of app is incompatible with every version of fmt.\n"
             "So, because root depends on both app ^1.0.0 and fmt ^1.0.0, version solving failed.");
}

TEST_CASE("solver: the provider's choice among allowed versions (standard fallback)") {
    TestProvider p;
    p.add("root", "1.0.0", {{"fmt", "^1.0.0"}});
    p.add("fmt", "1.0.0");
    p.add("fmt", "1.1.0");
    p.add("fmt", "1.2.0");
    p.avoid("fmt", "1.2.0"); // e.g. it needs C++23 and the root uses C++17
    CHECK(run(p) == Map{{"fmt", "1.1.0"}});
    // A locked version still wins.
    p.prefer("fmt", "1.2.0");
    CHECK(run(p) == Map{{"fmt", "1.2.0"}});
    // When every allowed version is avoided, the usual choice stands.
    TestProvider q;
    q.add("root", "1.0.0", {{"fmt", "^1.2.0"}});
    q.add("fmt", "1.2.0");
    q.avoid("fmt", "1.2.0");
    CHECK(run(q) == Map{{"fmt", "1.2.0"}});
}
