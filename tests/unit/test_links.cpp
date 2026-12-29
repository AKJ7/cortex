/**
 * @file test_links.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `links`: the native library a package provides, and two packages that provide the same one.
 */
#include "test.hpp"

#include "cx/project/manifest.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/publish.hpp"
#include "cx/resolve/links.hpp"
#include "cx/resolve/resolver.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace cx;

namespace {

ResolvedPackage package(std::string name, std::optional<std::string> library,
                        std::vector<std::string> dependencies = {}) {
    ResolvedPackage p;
    p.name = name;
    p.declaration.name = std::move(name);
    p.declaration.kind = Dependency::Kind::Registry;
    p.version = *Version::parse("1.0.0");
    p.links = std::move(library);
    p.dependencies = std::move(dependencies);
    return p;
}

Resolution app(std::vector<std::string> dependencies, std::vector<ResolvedPackage> packages) {
    Resolution res;
    res.root.name = "app";
    res.root_dependencies = std::move(dependencies);
    res.packages = std::move(packages);
    return res;
}

Result<Manifest> parse(std::string_view text) { return parse_manifest(text, "."); }

} // namespace

TEST_CASE("links: two packages with the same library are an error that names both paths") {
    const auto res = app({"png", "zlib-ng"},
                         {package("png", std::nullopt, {"zlib"}), package("zlib", "z"), package("zlib-ng", "z")});
    const auto checked = links::check(res);
    REQUIRE(!checked);
    CHECK_EQ(checked.error().message(),
             "`z` may be linked twice: `zlib` 1.0.0 from the registry (app -> png -> zlib), and `zlib-ng` 1.0.0 from "
             "the registry (app -> zlib-ng); two copies of a library in one program can fail to link or misbehave; "
             "they all say `links = \"z\"`, so keep only one of them");
    CHECK(checked.error().kind() == ErrorKind::Resolution);
}

TEST_CASE("links: different libraries, and one package reached twice, are fine") {
    CHECK_OK(links::check(
        app({"a", "b"}, {package("a", std::nullopt, {"z"}), package("b", "b", {"z"}), package("z", "z")})));
}

TEST_CASE("links: the root's own library, dev-dependencies and workspace members") {
    auto res = app({"zlib"}, {package("zlib", "z")});
    res.root.links = "z";
    const auto own = links::check(res);
    REQUIRE(!own);
    CHECK(own.error().message().find("`app` itself, and `zlib` 1.0.0 from the registry (app -> zlib)") !=
          std::string::npos);

    auto dev = app({"zlib"}, {package("zlib", "z"), package("miniz", "z")});
    CHECK_OK(links::check(dev)); // nothing links miniz
    dev.root_dev_dependencies = {"miniz"};
    CHECK_ERR(links::check(dev));

    // The synthetic root of a workspace isn't part of a path.
    auto workspace = app({"m"}, {package("m", std::nullopt, {"x", "y"}), package("x", "z"), package("y", "z")});
    workspace.root.name = "workspace";
    workspace.root.workspace_members = {"m"};
    const auto members = links::check(workspace);
    REQUIRE(!members);
    CHECK(members.error().message().find("(m -> x), and ") != std::string::npos);
}

TEST_CASE("links: programs that run on the host are a build of their own") {
    auto res = app({"zlib"}, {package("zlib", "z"), package("gen", std::nullopt, {"miniz"}), package("miniz", "z")});
    res.root_build_dependencies = {"gen"};
    CHECK_OK(links::check(res));

    res.packages.push_back(package("other", "z"));
    res.packages[1].dependencies.push_back("other");
    const auto host = links::check(res);
    REQUIRE(!host);
    CHECK(host.error().message().find("(app -> gen -> miniz)") != std::string::npos);
    CHECK(host.error().message().find("(app -> gen -> other)") != std::string::npos);
}

TEST_CASE("links: valid names") {
    for (const auto* name : {"z", "ssl", "stdc++fs", "boost_system-mt", "python3.12"}) {
        CHECK(links::is_valid_name(name));
    }
    for (const auto* name : {"", "a b", "a/b", "z\n", "\"z\""}) {
        CHECK(!links::is_valid_name(name));
    }
}

TEST_CASE("links: in cx.toml, in the index and in inherited declarations") {
    const auto m = parse(R"([package]
name = "p"
version = "1.0.0"
description = "d"
license = "MIT"

[lib]
links = "z"

[dependencies]
a = { version = "^1", links = "ssl", license = "Zlib" }
b = "^1"
)");
    REQUIRE_OK(m);
    CHECK_EQ(m->links, std::optional<std::string>{"z"});
    REQUIRE(m->dependencies.size() == 2u);
    CHECK_EQ(m->dependencies[0].links, std::optional<std::string>{"ssl"});
    CHECK_EQ(m->dependencies[0].license, std::optional<std::string>{"Zlib"}); // it used to be dropped
    CHECK(!m->dependencies[1].links);
    const auto text = registry::inline_dependency(m->dependencies[0]);
    REQUIRE_OK(text);
    CHECK(text->find("links = \"ssl\"") != std::string::npos);
    CHECK(text->find("license = \"Zlib\"") != std::string::npos);

    const auto url_of = [](const std::optional<std::string>&) -> Result<std::string> { return std::string{"R"}; };
    const auto entry = registry::make_index_entry(*m, "sha256:abc", "R", url_of);
    REQUIRE_OK(entry);
    const auto read = registry::parse_index_file(registry::serialize_index_version(*entry), "p", "test");
    REQUIRE_OK(read);
    CHECK_EQ(read->front().links, std::optional<std::string>{"z"});

    CHECK_ERR(parse("[package]\nname = \"p\"\n[lib]\nlinks = \"a b\"\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[dependencies]\na = { version = \"1\", links = \"\" }\n"));
}
