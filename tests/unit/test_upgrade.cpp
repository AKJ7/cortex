/**
 * @file test_upgrade.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx upgrade`: rewriting requirements, choosing targets, and editing cx.toml.
 */
#include "test.hpp"

#include "cx/commands/upgrade.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/manifest_edit.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace cx;

namespace {

Version v(std::string_view text) {
    auto parsed = Version::parse(text);
    return parsed ? *parsed : Version{};
}

/// raise_requirement() as a plain value: the new text, "" when it stays, "error" on failure.
std::string raised(std::string_view requirement, std::string_view target, bool named = false) {
    auto out = upgrade::raise_requirement(requirement, v(target), named);
    if (!out) {
        return "error";
    }
    return out->value_or("");
}

upgrade::Declaration declaration(std::string name, std::string requirement) {
    return {.manifest = "cx.toml",
            .section = "dependencies",
            .member = "",
            .name = std::move(name),
            .requirement = std::move(requirement)};
}

discover::OutdatedRow row(std::string name, std::string compatible, std::optional<std::string> latest) {
    return {.member = "",
            .name = std::move(name),
            .kind = "normal",
            .locked = std::nullopt,
            .compatible = std::move(compatible),
            .latest = std::move(latest)};
}

} // namespace

TEST_CASE("upgrade: requirements keep their operator") {
    CHECK_EQ(raised("^10.1", "10.2.1"), "^10.2.1");
    CHECK_EQ(raised("~1.2", "1.2.5"), "~1.2.5");
    CHECK_EQ(raised(">=1.2", "1.4.0"), ">=1.4.0");
    CHECK_EQ(raised("1.2", "1.3.0"), "1.3.0");
    CHECK_EQ(raised(" ^1.0 ", "2.0.0"), "^2.0.0");
    CHECK_EQ(raised("^1.0.0-beta.1", "1.0.0-beta.3"), "^1.0.0-beta.3");
    // The same versions written differently is no change.
    CHECK_EQ(raised("^1.1", "1.1.0"), "");
    CHECK_EQ(raised("^1.1.0", "1.1.0"), "");
    CHECK_EQ(raised("not a requirement", "1.0.0"), "error");
}

TEST_CASE("upgrade: pins, upper bounds and lists change only when named") {
    CHECK_EQ(raised("=1.2.3", "1.3.0"), "");
    CHECK_EQ(raised("=1.2.3", "1.3.0", true), "=1.3.0");
    CHECK_EQ(raised("<2", "2.1.0"), "");
    CHECK_EQ(raised("<2", "2.1.0", true), "^2.1.0");
    CHECK_EQ(raised(">=1, <2", "1.5.0"), "");
    CHECK_EQ(raised(">=1, <2", "1.5.0", true), ">=1.5.0, <2");
    CHECK_EQ(raised("<2, >1.0", "1.5.0", true), "<2, >=1.5.0");
    CHECK_EQ(raised(">=1, <2", "2.1.0", true), "^2.1.0");
    // Wildcards never change.
    CHECK_EQ(raised("*", "3.0.0", true), "");
    CHECK_EQ(raised("1.*", "1.4.0", true), "");
}

TEST_CASE("upgrade: compatible by default, incompatible held back or applied") {
    const std::vector<upgrade::Declaration> declared{declaration("fmt", "^10.1"), declaration("zlib", "^1.2"),
                                                     declaration("pinned", "=1.0.0"), declaration("same", "^2.0.0")};
    const std::vector<discover::OutdatedRow> rows{row("fmt", "10.2.1", "10.2.1"), row("zlib", "1.3.1", "2.0.0"),
                                                  row("pinned", "1.0.0", "1.4.0"), row("same", "2.0.0", "2.0.0")};
    auto compatible = upgrade::plan(declared, rows, {});
    REQUIRE_OK(compatible);
    REQUIRE(compatible->changes.size() == 2);
    CHECK_EQ(compatible->changes[0].declaration.name, "fmt");
    CHECK_EQ(compatible->changes[0].requirement, "^10.2.1");
    CHECK_EQ(compatible->changes[1].declaration.name, "zlib");
    CHECK_EQ(compatible->changes[1].requirement, "^1.3.1");
    // zlib 2.0.0 is held back; the pin isn't mentioned because it wouldn't change anyway.
    REQUIRE(compatible->held_back.size() == 1);
    CHECK_EQ(compatible->held_back[0].requirement, "^2.0.0");

    auto incompatible = upgrade::plan(declared, rows, {.names = {}, .incompatible = true});
    REQUIRE_OK(incompatible);
    REQUIRE(incompatible->changes.size() == 2);
    CHECK_EQ(incompatible->changes[1].requirement, "^2.0.0");
    CHECK(incompatible->changes[1].incompatible);
    CHECK(incompatible->held_back.empty());

    // Named, the pin moves too.
    auto named = upgrade::plan(declared, rows, {.names = {"pinned"}, .incompatible = true});
    REQUIRE_OK(named);
    REQUIRE(named->changes.size() == 1);
    CHECK_EQ(named->changes[0].requirement, "=1.4.0");
}

TEST_CASE("upgrade: declarations skip inherited and non-registry dependencies") {
    const auto m = parse_manifest(R"([package]
name = "app"

[dependencies]
fmt = "^10"
local = { path = "." }

[dev-dependencies]
doctest = { version = "^2.4", registry = "other" }

[target.'cfg(unix)'.dependencies]
unixy = "~1.0"

[build-dependencies]
gen = "^1"
)",
                                  std::filesystem::temp_directory_path());
    REQUIRE_OK(m);
    const auto found = upgrade::declarations(*m, "");
    REQUIRE(found.size() == 4);
    CHECK_EQ(found[0].name, "fmt");
    CHECK_EQ(found[0].section, "dependencies");
    CHECK_EQ(found[1].name, "unixy");
    CHECK_EQ(found[1].section, "target.\"cfg(unix)\".dependencies");
    CHECK_EQ(found[2].name, "doctest");
    CHECK_EQ(found[2].section, "dev-dependencies");
    CHECK_EQ(found[3].name, "gen");
    CHECK_EQ(found[3].section, "build-dependencies");
}

TEST_CASE("manifest_edit: set_dependency_requirement keeps the rest of the line") {
    const std::string text = "[dependencies]\n"
                             "fmt = \"^10.1\" # the formatter\n"
                             "spdlog = { version = '^1.12', features = [\"x\"] }\n"
                             "\n"
                             "[target.'cfg(unix)'.dependencies]\n"
                             "unixy = \"~1.0\"\n"
                             "\n"
                             "[dev-dependencies.doctest]\n"
                             "version = \"^2.4\" # tests\n"
                             "registry = \"other\"\n";
    auto out = set_dependency_requirement(text, "dependencies", "fmt", "^10.2.1");
    REQUIRE_OK(out);
    out = set_dependency_requirement(*out, "dependencies", "spdlog", "^1.14.1");
    REQUIRE_OK(out);
    out = set_dependency_requirement(*out, "target.\"cfg(unix)\".dependencies", "unixy", "~1.0.4");
    REQUIRE_OK(out);
    out = set_dependency_requirement(*out, "dev-dependencies", "doctest", "^2.4.11");
    REQUIRE_OK(out);
    CHECK_EQ(*out, "[dependencies]\n"
                   "fmt = \"^10.2.1\" # the formatter\n"
                   "spdlog = { version = \"^1.14.1\", features = [\"x\"] }\n"
                   "\n"
                   "[target.'cfg(unix)'.dependencies]\n"
                   "unixy = \"~1.0.4\"\n"
                   "\n"
                   "[dev-dependencies.doctest]\n"
                   "version = \"^2.4.11\" # tests\n"
                   "registry = \"other\"\n");
    CHECK_ERR(set_dependency_requirement(text, "dependencies", "missing", "^1"));
    CHECK_ERR(set_dependency_requirement("[dependencies]\nx = { path = \"y\" }\n", "dependencies", "x", "^1"));
}

TEST_CASE("manifest_edit: set_dependency_requirement in [workspace.dependencies]") {
    auto out = set_dependency_requirement("[workspace]\nmembers = [\"a\"]\n\n[workspace.dependencies]\nfmt = \"^10\"\n",
                                          "workspace.dependencies", "fmt", "^11.0.0");
    REQUIRE_OK(out);
    CHECK_EQ(*out, "[workspace]\nmembers = [\"a\"]\n\n[workspace.dependencies]\nfmt = \"^11.0.0\"\n");
}
