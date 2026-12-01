#include "test.hpp"

#include "cx/commands/tree.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/term.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace cx;

namespace {

Dependency registry_dep(std::string name, std::string requirement, std::vector<std::string> features = {}) {
    Dependency d;
    d.name = std::move(name);
    d.kind = Dependency::Kind::Registry;
    d.registry.requirement = std::move(requirement);
    d.features = std::move(features);
    return d;
}

ResolvedPackage package(std::string name, std::string_view version, std::vector<Dependency> deps = {},
                        std::vector<std::string> features = {}) {
    ResolvedPackage p;
    p.name = name;
    p.version = *Version::parse(version);
    p.declaration = registry_dep(name, "*");
    Manifest m;
    m.name = std::move(name);
    m.version = std::string{version};
    for (const auto& d : deps) {
        p.dependencies.push_back(d.name);
    }
    m.dependencies = std::move(deps);
    p.manifest = std::move(m);
    p.features = std::move(features);
    return p;
}

/// app ─┬─ png ── zlib
///      ├─ img ─┬─ zlib        (a diamond: zlib's shortest path goes through png)
///      │       └─ fmt[color]  (img's `pretty` feature turns on color)
///      └─ fmt                 (declared with features = ["json"])
/// [dev-dependencies] doctest
Resolution fixture() {
    term::set_color_mode(term::ColorMode::Never);
    Resolution res;
    res.root.name = "app";
    res.root.version = "0.1.0";
    res.root.root = "/work/app";
    res.root.dependencies = {registry_dep("png", "^1.6"), registry_dep("img", "^2"),
                             registry_dep("fmt", "^11", {"json"})};
    res.root.dev_dependencies = {registry_dep("doctest", "^2.4")};
    res.root_dependencies = {"png", "img", "fmt"};
    res.root_dev_dependencies = {"doctest"};

    auto img =
        package("img", "2.1.0", {registry_dep("zlib", "^1.3"), registry_dep("fmt", "^11")}, {"default", "pretty"});
    img.manifest->features = {{"default", {"pretty"}}, {"pretty", {"fmt/color"}}};
    auto fmt = package("fmt", "11.0.2", {}, {"color", "json"});
    res.packages = {package("zlib", "1.3.1"), fmt, package("png", "1.6.43", {registry_dep("zlib", "^1.2")}), img,
                    package("doctest", "2.4.11")};
    res.packages.back().dev_only = true;
    res.lockfile.packages.push_back({.name = "winonly", .version = "1.0.0", .source = "registry+x"});
    return res;
}

} // namespace

TEST_CASE("tree: the normal tree marks repeated packages") {
    const auto res = fixture();
    CHECK_EQ(tree::format_tree(res), std::string{"app v0.1.0 (/work/app)\n"
                                                 "├── png v1.6.43\n"
                                                 "│   └── zlib v1.3.1\n"
                                                 "├── img v2.1.0 [default, pretty]\n"
                                                 "│   ├── zlib v1.3.1\n"
                                                 "│   └── fmt v11.0.2 [color, json]\n"
                                                 "└── fmt v11.0.2 [color, json]\n"
                                                 "\n"
                                                 "[dev-dependencies]\n"
                                                 "└── doctest v2.4.11\n"});
}

TEST_CASE("tree: --depth and --edges features") {
    const auto res = fixture();
    CHECK_EQ(tree::format_tree(res, {.depth = 1, .features = true}),
             std::string{"app v0.1.0 (/work/app)\n"
                         "├── png v1.6.43\n"
                         "├── img v2.1.0 [default, pretty]\n"
                         "└── fmt v11.0.2 [color, json] (enables json)\n"
                         "\n"
                         "[dev-dependencies]\n"
                         "└── doctest v2.4.11\n"});
    const auto full = tree::format_tree(res, {.features = true});
    CHECK(full.contains("│   └── fmt v11.0.2 [color, json] (enables color via pretty)\n"));
}

TEST_CASE("tree: --invert walks up to the root") {
    const auto res = fixture();
    auto inverted = tree::format_inverted(res, "zlib");
    REQUIRE_OK(inverted);
    CHECK_EQ(*inverted, std::string{"zlib v1.3.1\n"
                                    "├── img v2.1.0 [default, pretty]\n"
                                    "│   └── app v0.1.0\n"
                                    "└── png v1.6.43\n"
                                    "    └── app v0.1.0\n"});
    auto shallow = tree::format_inverted(res, "zlib", {.depth = 1});
    REQUIRE_OK(shallow);
    CHECK_EQ(*shallow, std::string{"zlib v1.3.1\n"
                                   "├── img v2.1.0 [default, pretty]\n"
                                   "└── png v1.6.43\n"});
    auto dev = tree::format_inverted(res, "doctest");
    REQUIRE_OK(dev);
    CHECK_EQ(*dev, std::string{"doctest v2.4.11\n└── app v0.1.0 (dev)\n"});
    CHECK_ERR(tree::format_inverted(res, "nope"));
}

TEST_CASE("why: the shortest path, with requirements") {
    const auto res = fixture();
    auto out = tree::why(res, "zlib");
    REQUIRE_OK(out);
    CHECK_EQ(*out, std::string{"app v0.1.0 (/work/app)\n"
                               "└── png v1.6.43 (png = \"^1.6\", [dependencies] of app)\n"
                               "    └── zlib v1.3.1 (zlib = \"^1.2\", [dependencies] of png v1.6.43)\n"});
    auto dev = tree::why(res, "doctest");
    REQUIRE_OK(dev);
    CHECK(dev->contains("doctest v2.4.11 (doctest = \"^2.4\", [dev-dependencies] of app)"));
}

TEST_CASE("why: features name what enabled them") {
    const auto res = fixture();
    auto color = tree::why(res, "fmt[color]");
    REQUIRE_OK(color);
    CHECK(color->contains("└── fmt v11.0.2 [color, json] (fmt = { version = \"^11\", features = [\"json\"] }, "
                          "[dependencies] of app)\n"));
    CHECK(color->contains("fmt[color] is enabled by:\n  - the feature `pretty` of img v2.1.0 (\"fmt/color\")\n"));
    auto json = tree::why(res, "fmt[json]");
    REQUIRE_OK(json);
    CHECK(json->contains("  - the declaration in [dependencies] of app (`features = [\"json\"]`)\n"));
    auto pretty = tree::why(res, "img[pretty]");
    REQUIRE_OK(pretty);
    CHECK(pretty->contains("its own feature `default` (default = [\"pretty\"])"));
}

TEST_CASE("why: what isn't a dependency") {
    const auto res = fixture();
    auto missing = tree::why(res, "nope");
    REQUIRE(!missing);
    CHECK_EQ(missing.error().message(), std::string{"`nope` is not a dependency of `app`"});
    auto other_platform = tree::why(res, "winonly");
    REQUIRE(!other_platform);
    CHECK(other_platform.error().message().contains("only a dependency on other platforms"));
    auto off = tree::why(res, "fmt[std]");
    REQUIRE(!off);
    CHECK_EQ(off.error().message(),
             std::string{"`fmt` is a dependency, but its feature `std` is not enabled (enabled: color, json)"});
    CHECK_ERR(tree::why(res, "fmt[color"));
}

TEST_CASE("tree: declarations as they read in cx.toml") {
    CHECK_EQ(tree::format_declaration(registry_dep("fmt", "^11")), std::string{"fmt = \"^11\""});
    Dependency git;
    git.name = "json";
    git.kind = Dependency::Kind::Git;
    git.git.url = "https://example.com/json.git";
    git.git.tag = "v3";
    CHECK_EQ(tree::format_declaration(git),
             std::string{"json = { git = \"https://example.com/json.git\", tag = \"v3\" }"});
    Dependency sys;
    sys.name = "zlib";
    sys.kind = Dependency::Kind::System;
    CHECK_EQ(tree::format_declaration(sys), std::string{"zlib = { system = true }"});
}
