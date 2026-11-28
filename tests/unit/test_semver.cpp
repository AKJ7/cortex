#include "test.hpp"

#include "cx/resolve/semver.hpp"

#include <cstddef>

using namespace cx;

namespace {
Version v(std::string_view text) {
    auto parsed = Version::parse(text);
    return parsed ? *parsed : Version{999, 999, 999, {}, {}};
}
} // namespace

TEST_CASE("semver: parse and print") {
    for (std::string_view text : {"0.0.0", "1.2.3", "1.2.3-alpha.1", "10.20.30-rc.1+build.5"}) {
        const auto parsed = Version::parse(text);
        REQUIRE_OK(parsed);
        CHECK_EQ(parsed->to_string(), std::string{text});
    }
    CHECK_ERR(Version::parse("1.2"));
    CHECK_ERR(Version::parse("1.2.3.4"));
    CHECK_ERR(Version::parse("01.2.3"));
    CHECK_ERR(Version::parse("1.2.3-"));
    CHECK_ERR(Version::parse("1.2.3-a..b"));
    CHECK_ERR(Version::parse("a.b.c"));
}

TEST_CASE("semver: precedence") {
    // The ordering example from the semver specification.
    const std::vector<std::string_view> ordered{"1.0.0-alpha",      "1.0.0-alpha.1", "1.0.0-alpha.beta",
                                                "1.0.0-beta",       "1.0.0-beta.2",  "1.0.0-beta.11",
                                                "1.0.0-rc.1",       "1.0.0",         "1.0.1",
                                                "1.1.0",            "2.0.0"};
    for (std::size_t i = 0; i + 1 < ordered.size(); ++i) {
        CHECK(v(ordered[i]) < v(ordered[i + 1]));
    }
    CHECK(v("1.0.0+a") == v("1.0.0+b"));
}

TEST_CASE("semver: successor is the next version") {
    CHECK(v("1.2.3") < v("1.2.3").successor());
    CHECK(v("1.2.3").successor() < v("1.2.4-alpha"));
    CHECK(v("1.2.3-a") < v("1.2.3-a").successor());
    CHECK(v("1.2.3-a").successor() < v("1.2.3-a.1"));
    CHECK(Version::lowest() <= v("0.0.0-0"));
    CHECK(Version::lowest() < v("0.0.0-alpha"));
}
