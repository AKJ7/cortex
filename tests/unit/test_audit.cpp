#include "test.hpp"

#include "cx/commands/audit.hpp"

using namespace cx;

namespace {

constexpr std::string_view kAdvisory = R"([advisory]
id = "CX-2026-0001"
package = "mathx"
title = "Overflow in mathx::add"
url = "https://example.invalid/CX-2026-0001"

[versions]
affected = [">=1.0.0, <1.2.0", "=2.0.0"]
patched = [">=1.2.0"]
)";

Version v(std::string_view text) { return *Version::parse(text); }

} // namespace

TEST_CASE("audit: parsing and range matching") {
    const auto a = audit::parse_advisory(kAdvisory, "test.toml");
    REQUIRE_OK(a);
    CHECK_EQ(a->id, "CX-2026-0001");
    CHECK_EQ(a->package, "mathx");
    CHECK(!a->informational);
    CHECK(audit::affects(*a, v("1.0.0")));
    CHECK(audit::affects(*a, v("1.1.9")));
    CHECK(!audit::affects(*a, v("1.2.0")));
    CHECK(audit::affects(*a, v("2.0.0")));
    CHECK(!audit::affects(*a, v("2.0.1")));
    CHECK(!audit::affects(*a, v("0.9.0")));
}

TEST_CASE("audit: findings for a lockfile") {
    auto vuln = audit::parse_advisory(kAdvisory, "a.toml");
    auto unmaintained = audit::parse_advisory(
        "[advisory]\nid = \"CX-2026-0002\"\npackage = \"old\"\ntitle = \"t\"\ninformational = \"unmaintained\"\n"
        "[versions]\naffected = [\"*\"]\n",
        "b.toml");
    auto withdrawn = audit::parse_advisory("[advisory]\nid = \"CX-2026-0003\"\npackage = \"mathx\"\ntitle = \"t\"\n"
                                           "withdrawn = \"2026-02-01\"\n[versions]\naffected = [\"*\"]\n",
                                           "c.toml");
    REQUIRE_OK(vuln);
    REQUIRE_OK(unmaintained);
    REQUIRE_OK(withdrawn);
    Lockfile lock;
    lock.packages.push_back({.name = "mathx", .version = "1.1.0", .source = "registry+x"});
    lock.packages.push_back({.name = "old", .version = "0.3.0", .source = "registry+x"});
    lock.packages.push_back({.name = "fine", .version = "1.0.0", .source = "registry+x"});
    const std::vector advisories{*vuln, *unmaintained, *withdrawn};
    const auto findings = audit::check(lock, advisories);
    REQUIRE(findings.size() == 2u);
    CHECK_EQ(findings[0].package->name, "mathx");
    CHECK(!findings[0].is_warning());
    CHECK_EQ(findings[1].package->name, "old");
    CHECK(findings[1].is_warning());
}

TEST_CASE("audit: invalid advisories") {
    CHECK_ERR(audit::parse_advisory("[versions]\naffected = [\"*\"]\n", "x"));
    CHECK_ERR(audit::parse_advisory("[advisory]\nid = \"a\"\npackage = \"p\"\n", "x"));
    CHECK_ERR(audit::parse_advisory("[advisory]\nid = \"a\"\npackage = \"p\"\n[versions]\naffected = []\n", "x"));
    CHECK_ERR(audit::parse_advisory("[advisory]\nid = \"a\"\npackage = \"p\"\n[versions]\naffected = [\"nope\"]\n",
                                    "x"));
}
