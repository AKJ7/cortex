#include "test.hpp"

#include "cx/resolve/version_set.hpp"

#include <algorithm>
#include <random>

using namespace cx;

namespace {

Version v(std::string_view text) {
    auto parsed = Version::parse(text);
    return parsed ? *parsed : Version{999, 999, 999, {}, {}};
}

VersionSet req(std::string_view text) {
    auto parsed = VersionSet::parse_requirement(text);
    return parsed ? *parsed : VersionSet::empty();
}

/// Checks that `requirement` contains exactly the versions in `in` and none in `out`.
void check_requirement(std::string_view requirement, std::vector<std::string_view> in,
                       std::vector<std::string_view> out) {
    const auto set = VersionSet::parse_requirement(requirement);
    if (!CHECK_OK(set)) {
        return;
    }
    for (auto text : in) {
        if (!set->contains(v(text))) {
            CHECK(std::format("{} should contain {}", requirement, text).empty());
        }
    }
    for (auto text : out) {
        if (set->contains(v(text))) {
            CHECK(std::format("{} should not contain {}", requirement, text).empty());
        }
    }
}

} // namespace

TEST_CASE("version_set: requirement table") {
    check_requirement("1.2.3", {"1.2.3", "1.9.0"}, {"1.2.2", "2.0.0", "2.0.0-alpha"});
    check_requirement("^1.2.3", {"1.2.3", "1.99.99"}, {"1.2.3-pre", "2.0.0"});
    check_requirement("^0.2.3", {"0.2.3", "0.2.9"}, {"0.3.0", "0.2.2"});
    check_requirement("^0.0.3", {"0.0.3"}, {"0.0.4", "0.0.2"});
    check_requirement("^1.2", {"1.2.0", "1.5.0"}, {"1.1.9", "2.0.0"});
    check_requirement("^0", {"0.0.0", "0.9.9"}, {"1.0.0"});
    check_requirement("~1.2.3", {"1.2.3", "1.2.9"}, {"1.3.0"});
    check_requirement("~1", {"1.0.0", "1.9.0"}, {"2.0.0"});
    check_requirement("=1.2.3", {"1.2.3", "1.2.3+build"}, {"1.2.4", "1.2.3-pre"});
    check_requirement("=1.2", {"1.2.0", "1.2.9"}, {"1.3.0"});
    check_requirement(">=1.2, <1.5", {"1.2.0", "1.4.9"}, {"1.5.0", "1.1.0"});
    check_requirement(">1.2.3", {"1.2.4"}, {"1.2.3"});
    check_requirement(">1.2", {"1.3.0"}, {"1.2.9"});
    check_requirement("<=1.2.3", {"1.2.3", "0.1.0"}, {"1.2.4"});
    check_requirement("<=1.2", {"1.2.9"}, {"1.3.0"});
    check_requirement("1.*", {"1.0.0", "1.9.9"}, {"2.0.0", "0.9.0"});
    check_requirement("*", {"0.0.0", "99.0.0"}, {});
    CHECK_ERR(VersionSet::parse_requirement(""));
    CHECK_ERR(VersionSet::parse_requirement(">=1.2,"));
    CHECK_ERR(VersionSet::parse_requirement("^x"));
    CHECK_ERR(VersionSet::parse_requirement("1.2-beta"));
}

TEST_CASE("version_set: display") {
    CHECK_EQ(req("^1.2.3").to_string(), "^1.2.3");
    CHECK_EQ(req("^0.2.3").to_string(), "^0.2.3");
    CHECK_EQ(req(">=1.2.3, <1.5.0").to_string(), ">=1.2.3, <1.5.0");
    CHECK_EQ(req("=1.2.3").to_string(), "1.2.3");
    CHECK_EQ(req("*").to_string(), "*");
    CHECK_EQ(req(">=2").to_string(), ">=2.0.0");
    CHECK_EQ(req("<3").to_string(), "<3.0.0");
    CHECK_EQ(req("^1").unite(req("^3")).to_string(), "^1.0.0 || ^3.0.0");
}

TEST_CASE("version_set: algebra matches brute force") {
    // Universe of versions to test membership against, including pre-releases.
    std::vector<Version> universe;
    for (std::uint64_t major = 0; major < 4; ++major) {
        for (std::uint64_t minor = 0; minor < 3; ++minor) {
            for (std::uint64_t patch = 0; patch < 3; ++patch) {
                universe.push_back({major, minor, patch, {}, {}});
                universe.push_back({major, minor, patch, {Version::Identifier{std::string{"rc"}}}, {}});
            }
        }
    }
    std::mt19937 rng{12345};
    const auto random_version = [&] { return universe[rng() % universe.size()]; };
    const auto random_set = [&] {
        VersionSet s;
        const auto pieces = rng() % 3;
        for (unsigned i = 0; i < pieces; ++i) {
            const auto a = random_version();
            const auto b = random_version();
            const bool unbounded = rng() % 5 == 0;
            s = s.unite(VersionSet::between(std::min(a, b), unbounded ? std::nullopt : std::optional{std::max(a, b)}));
        }
        if (rng() % 7 == 0) {
            s = s.unite(VersionSet::exact(random_version()));
        }
        return rng() % 4 == 0 ? s.complement() : s;
    };

    for (int round = 0; round < 500; ++round) {
        const auto a = random_set();
        const auto b = random_set();
        CHECK(a.complement().complement() == a);
        CHECK(a.intersect(a.complement()).is_empty());
        CHECK(a.unite(a.complement()).is_full());
        CHECK(a.unite(b).complement() == a.complement().intersect(b.complement()));
        CHECK(a.intersect(b).is_subset_of(a));
        CHECK(a.is_disjoint(b) == a.intersect(b).is_empty());
        for (const auto& x : universe) {
            if (a.intersect(b).contains(x) != (a.contains(x) && b.contains(x)) ||
                a.unite(b).contains(x) != (a.contains(x) || b.contains(x)) ||
                a.complement().contains(x) == a.contains(x)) {
                CHECK(std::format("membership mismatch for {} in round {}", x, round).empty());
                return;
            }
        }
    }
}
