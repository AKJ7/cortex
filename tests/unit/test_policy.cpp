/**
 * @file test_policy.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for SPDX license expressions and `[policy]`.
 */
#include "test.hpp"

#include "cx/commands/policy.hpp"
#include "cx/formats/spdx.hpp"
#include "cx/project/manifest.hpp"

#include <format>

using namespace cx;

namespace {

bool spdx_allows(std::string_view expression, const std::vector<std::string>& allowed) {
    auto parsed = spdx::parse(expression);
    return parsed && spdx::allowed(**parsed, allowed);
}

sbom::Component component(std::string name, std::optional<std::string> license,
                          std::string source = "registry+https://index.example") {
    sbom::Component c;
    c.name = std::move(name);
    c.version = "1.0.0";
    c.license = std::move(license);
    c.source = std::move(source);
    c.origin = "registry";
    return c;
}

} // namespace

TEST_CASE("spdx: parsing and normalized text") {
    auto e = spdx::parse("MIT OR (Apache-2.0 AND BSD-3-Clause)");
    REQUIRE_OK(e);
    CHECK((*e)->kind == spdx::Expression::Kind::Or);
    CHECK_EQ(spdx::to_string(**e), std::string{"MIT OR Apache-2.0 AND BSD-3-Clause"});
    // AND binds tighter than OR; parentheses come back only where needed.
    auto and_or = spdx::parse("(MIT or Zlib) and BSL-1.0");
    REQUIRE_OK(and_or);
    CHECK_EQ(spdx::to_string(**and_or), std::string{"(MIT OR Zlib) AND BSL-1.0"});
    auto with = spdx::parse("GPL-2.0-only WITH Classpath-exception-2.0");
    REQUIRE_OK(with);
    CHECK_EQ((*with)->license, std::string{"GPL-2.0-only WITH Classpath-exception-2.0"});
    auto plus = spdx::parse("LGPL-2.1+ OR LicenseRef-acme");
    REQUIRE_OK(plus);
    CHECK_EQ(spdx::to_string(**plus), std::string{"LGPL-2.1+ OR LicenseRef-acme"});

    CHECK_ERR(spdx::parse(""));
    CHECK_ERR(spdx::parse("MIT OR"));
    CHECK_ERR(spdx::parse("(MIT"));
    CHECK_ERR(spdx::parse("MIT Apache-2.0"));
    CHECK_ERR(spdx::parse("(MIT OR Zlib) WITH x"));
    CHECK_ERR(spdx::parse("(MIT WITH x) WITH y")); // found by fuzzing: its text didn't parse again
    CHECK_ERR(spdx::parse("MIT/Apache-2.0"));
    CHECK_ERR(spdx::parse("MIT And Zlib")); // mixed-case operators aren't operators
}

TEST_CASE("spdx: evaluation against allowed licenses") {
    const std::vector<std::string> allowed{"MIT", "Apache-2.0", "BSD-3-Clause"};
    CHECK(spdx_allows("MIT", allowed));
    CHECK(spdx_allows("mit", allowed)); // identifiers are case-insensitive
    CHECK(spdx_allows("MIT OR GPL-3.0-only", allowed));
    CHECK(!spdx_allows("MIT AND GPL-3.0-only", allowed));
    CHECK(spdx_allows("GPL-3.0-only OR (MIT AND Apache-2.0)", allowed));
    CHECK(!spdx_allows("GPL-2.0-only WITH Classpath-exception-2.0", {"GPL-2.0-only"}));
    CHECK(spdx_allows("GPL-2.0-only WITH Classpath-exception-2.0", {"GPL-2.0-only WITH Classpath-exception-2.0"}));
    auto e = spdx::parse("MIT AND (GPL-3.0-only OR AGPL-3.0-only)");
    REQUIRE_OK(e);
    CHECK(spdx::disallowed(**e, allowed) == std::vector<std::string>{"GPL-3.0-only", "AGPL-3.0-only"});
}

TEST_CASE("policy: licenses, unlicensed packages and exceptions") {
    PolicySpec spec;
    spec.licenses = std::vector<std::string>{"MIT", "Apache-2.0"};
    std::vector<sbom::Component> list{component("dual", "MIT OR GPL-3.0-only"), component("gpl", "GPL-3.0-only"),
                                      component("none", std::nullopt), component("broken", "MIT OR")};
    auto report = policy::check(spec, list);
    REQUIRE(report.violations.size() == 3u);
    CHECK_EQ(report.checked, std::size_t{4});
    CHECK_EQ(report.violations[0].package, std::string{"broken"});
    CHECK(report.violations[0].kind == policy::Violation::Kind::InvalidLicense);
    CHECK_EQ(report.violations[1].package, std::string{"gpl"});
    CHECK(report.violations[1].kind == policy::Violation::Kind::License);
    CHECK(report.violations[1].exception.find("license = \"GPL-3.0-only\"") != std::string::npos);
    CHECK(report.violations[2].kind == policy::Violation::Kind::Unlicensed);
    CHECK(report.violations[2].warning); // the default is "warn"

    spec.unlicensed = PolicySpec::Unlicensed::Deny;
    spec.exceptions = {{.package = "gpl", .license = "GPL-3.0-only", .source = std::nullopt, .reason = "dev tool"},
                       {.package = "unused", .license = "MIT", .source = std::nullopt, .reason = "x"}};
    list.pop_back();
    report = policy::check(spec, list);
    REQUIRE(report.violations.size() == 1u);
    CHECK_EQ(report.violations[0].package, std::string{"none"});
    CHECK(!report.violations[0].warning);
    CHECK(report.unused_exceptions == std::vector<std::string>{"unused"});

    // An exception for another license doesn't help.
    spec.exceptions[0].license = "AGPL-3.0-only";
    CHECK_EQ(policy::check(spec, list).violations.size(), std::size_t{2});

    spec.unlicensed = PolicySpec::Unlicensed::Allow;
    spec.licenses.reset();
    CHECK(policy::check(spec, list).violations.empty());
}

TEST_CASE("policy: sources, dev-dependencies and members") {
    PolicySpec spec;
    spec.unlicensed = PolicySpec::Unlicensed::Allow;
    spec.sources = std::vector<std::string>{"registry+https://index.example", "git+https://github.com/acme/*"};
    auto git_ok = component("acme", "MIT", "git+https://github.com/acme/lib?tag=v1");
    auto git_bad = component("other", "MIT", "git+https://github.com/someone/lib?tag=v1");
    auto inside = component("vendored", "MIT", "path+third_party/vendored");
    auto outside = component("sibling", "MIT", "path+../sibling");
    auto system = component("zlib", "Zlib", "");
    auto member = component("member", std::nullopt, "path+member");
    auto dev = component("devtool", "MIT", "git+https://example.com/devtool");
    dev.scope = sbom::Scope::Dev;
    std::vector<sbom::Component> list{git_ok, git_bad, inside, outside, system, member, dev};
    auto report = policy::check(spec, list, {"member"});
    REQUIRE(report.violations.size() == 3u);
    CHECK_EQ(report.violations[0].package, std::string{"devtool"});
    CHECK(report.violations[0].scope == sbom::Scope::Dev);
    CHECK_EQ(report.violations[1].package, std::string{"other"});
    CHECK_EQ(report.violations[2].package, std::string{"sibling"});
    CHECK_EQ(report.checked, std::size_t{6});

    spec.dev = false;
    spec.exceptions = {
        {.package = "other", .license = std::nullopt, .source = "git+https://github.com/someone/*", .reason = "fork"}};
    report = policy::check(spec, list, {"member"});
    REQUIRE(report.violations.size() == 1u);
    CHECK_EQ(report.violations[0].package, std::string{"sibling"});
}

TEST_CASE("policy: denied packages, with and without versions") {
    CHECK(policy::denies("leftpad", "leftpad", std::string{"1.0.0"}));
    CHECK(policy::denies("leftpad", "leftpad", std::nullopt));
    CHECK(policy::denies("openssl@<3", "openssl", std::string{"1.1.1"}));
    CHECK(!policy::denies("openssl@<3", "openssl", std::string{"3.0.1"}));
    CHECK(!policy::denies("openssl@<3", "openssl", std::nullopt));
    CHECK(!policy::denies("openssl", "openssl-extra", std::string{"1.0.0"}));

    PolicySpec spec;
    spec.unlicensed = PolicySpec::Unlicensed::Allow;
    spec.deny = {"leftpad"};
    // Exceptions don't apply to denied packages.
    spec.exceptions = {{.package = "leftpad", .license = std::nullopt, .source = std::nullopt, .reason = "x"}};
    auto report = policy::check(spec, {component("leftpad", "MIT")});
    REQUIRE(report.violations.size() == 1u);
    CHECK(report.violations[0].kind == policy::Violation::Kind::Denied);
    CHECK(report.violations[0].exception.empty());
}

TEST_CASE("policy: [policy] in cx.toml") {
    auto m = parse_manifest(R"([package]
name = "app"

[policy]
licenses = ["MIT", "Apache-2.0"]
unlicensed = "deny"
sources = ["registry+https://index.example"]
deny = ["openssl@<3", "leftpad"]
dev = false

[[policy.exception]]
package = "readline"
license = "GPL-3.0-or-later"
reason = "only used by the dev REPL example"
)",
                            "/app");
    REQUIRE_OK(m);
    REQUIRE(m->policy.has_value());
    CHECK(m->policy->licenses == std::optional<std::vector<std::string>>{{"MIT", "Apache-2.0"}});
    CHECK(m->policy->unlicensed == PolicySpec::Unlicensed::Deny);
    CHECK_EQ(m->policy->deny.size(), std::size_t{2});
    CHECK(!m->policy->dev);
    REQUIRE(m->policy->exceptions.size() == 1u);
    CHECK_EQ(m->policy->exceptions[0].reason, std::string{"only used by the dev REPL example"});
    CHECK_EQ(needed_cx_version(*m).second, std::string{"[policy]"});

    const auto bad = [](std::string_view policy) {
        return parse_manifest(std::format("[package]\nname = \"app\"\n[policy]\n{}\n", policy), "/app");
    };
    CHECK_ERR(bad("unlicensed = \"maybe\""));
    CHECK_ERR(bad("licenses = [\"MIT OR Zlib\"]"));
    CHECK_ERR(bad("licenses = [\"MIT/2\"]"));
    CHECK_ERR(bad("deny = [\"Not A Name\"]"));
    CHECK_ERR(bad("deny = [\"x@>=>1\"]"));
    CHECK_ERR(bad("[[policy.exception]]\npackage = \"x\"")); // no reason
    CHECK_ERR(bad("[[policy.exception]]\npackage = \"x\"\nreason = \"r\"\nlicense = \"(\""));
    auto plain = parse_manifest("[package]\nname = \"app\"\n", "/app");
    REQUIRE_OK(plain);
    CHECK(!plain->policy.has_value());
}
