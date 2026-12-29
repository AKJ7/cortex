/**
 * @file test_scopes.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for scoped package names, `<scope>/<name>`: names, files, manifests and registry ownership.
 */
#include "test.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/scaffold.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/owners.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/server.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/fs.hpp"

#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace cx;

namespace {

using std::filesystem::path;

struct TempDir {
    path dir;
    TempDir() {
        std::error_code ec;
        dir = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
              std::format("cx-test-scopes-{:x}", std::random_device{}());
        (void)fs::create_directories(dir);
    }
    ~TempDir() { (void)fs::remove_all(dir); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Result<Manifest> load(const path& dir, std::string_view text) {
    return fs::write_file(dir / "cx.toml", text).and_then([&] { return load_manifest(dir); });
}

/// The upload body of a header-only package.
Result<std::string> upload(const path& dir, std::string_view name, std::string_view version) {
    const auto src = dir / std::format("{}-{}", package_file_name(name), version);
    return fs::write_file(src / "include" / "x.hpp", "#pragma once\n")
        .and_then([&] {
            return load(src, std::format("[package]\nname = \"{}\"\nversion = \"{}\"\ndescription = \"d\"\n"
                                         "license = \"MIT\"\n",
                                         name, version));
        })
        .and_then([&](const Manifest& manifest) {
            return registry::build_archive(manifest, src / "target")
                .and_then([&](const registry::PackageArchive& archive) {
                    const auto url_of = [](const std::optional<std::string>&) -> Result<std::string> {
                        return std::string{"x"};
                    };
                    return registry::make_index_entry(manifest, archive.checksum, "x", url_of)
                        .transform([&](const registry::IndexVersion& entry) {
                            return registry::upload_body(registry::serialize_index_version(entry), archive);
                        });
                });
        });
}

registry::server::HttpRequest request(std::string method, std::string target, const std::string& token,
                                      std::string body = {}) {
    registry::server::HttpRequest r{
        .method = std::move(method), .target = std::move(target), .headers = {}, .body = std::move(body)};
    if (!token.empty()) {
        r.headers.emplace("authorization", "Bearer " + token);
    }
    return r;
}

} // namespace

TEST_CASE("scopes: names") {
    for (const auto* name : {"zlib", "acme/zlib", "Acme-Corp/my_lib2"}) {
        CHECK(is_valid_package_name(name));
    }
    for (const auto* name : {"", "/zlib", "acme/", "acme//zlib", "a/b/c", "1a/zlib", "acme/1z", "ac.me/zlib",
                             "acme zlib", "cx/fmt", "std/fmt", "CORTEX/fmt"}) {
        CHECK(!is_valid_package_name(name));
    }
    CHECK(is_valid_package_name("cx")); // only the scope is reserved
    CHECK(!is_valid_name("acme/zlib"));
    CHECK_EQ(package_name_rule("std/fmt"), std::string{"the scope `std` is reserved"});

    CHECK_EQ(package_scope("acme/zlib"), std::string_view{"acme"});
    CHECK_EQ(package_scope("zlib"), std::string_view{""});
    CHECK_EQ(package_base_name("acme/zlib"), std::string_view{"zlib"});
    CHECK_EQ(package_base_name("zlib"), std::string_view{"zlib"});
    CHECK_EQ(package_file_name("acme/zlib"), std::string{"acme.zlib"});
    CHECK_EQ(to_identifier("acme/my-lib"), std::string{"acme_my_lib"});
    CHECK_EQ(library_alias("acme/zlib"), std::string{"acme::zlib"});
    CHECK_EQ(library_alias("fmt"), std::string{"fmt::fmt"});

    const auto split = [](std::string_view text) {
        const auto parts = split_package_item(text);
        return parts ? std::format("{}|{}", parts->first, parts->second) : std::string{"-"};
    };
    CHECK_EQ(split("fmt/color"), std::string{"fmt|color"});
    CHECK_EQ(split("acme/zlib/fast"), std::string{"acme/zlib|fast"});
    CHECK_EQ(split("acme/zlib/DIR=a/b"), std::string{"acme/zlib|DIR=a/b"});
    CHECK_EQ(split("color"), std::string{"-"});

    // Below its own directory, so `acme/zlib` can't meet the file of a package `acme`.
    CHECK_EQ(registry::index_path("acme/zlib"), std::string{"scopes/acme/zlib"});
    CHECK_EQ(registry::index_path("Acme/ZLib"), std::string{"scopes/acme/zlib"});
    CHECK_EQ(registry::index_path("zlib"), std::string{"zl/ib/zlib"});
}

TEST_CASE("scopes: manifests") {
    const TempDir temp;
    const auto m = load(temp.dir, R"([package]
name = "acme/app"

[dependencies]
"acme/zlib" = "^1.3"
"acme/extra" = { version = "1", optional = true }

[features]
fast = ["acme/zlib/simd"]
more = ["dep:acme/extra"]
)");
    REQUIRE_OK(m);
    CHECK_EQ(m->name, std::string{"acme/app"});
    CHECK_EQ(m->dependencies.size(), std::size_t{2});
    CHECK_EQ(needed_cx_version(*m).first.to_string(), std::string{"1.6.0"});

    // The key must be quoted, and the error says so.
    const auto unquoted = toml::parse("[dependencies]\nacme/zlib = \"1\"\n");
    REQUIRE(!unquoted);
    CHECK(unquoted.error().message().contains("write \"acme/zlib\" in quotes"));

    // Scopes are for packages cx resolves, not for names other tools look up.
    for (const auto* source : {"system = true", "vcpkg = true"}) {
        const auto external = load(temp.dir, std::format("[package]\nname = \"app\"\n[dependencies]\n"
                                                         "\"acme/zlib\" = {{ {} }}\n",
                                                         source));
        REQUIRE(!external);
        CHECK(external.error().message().contains("has a scope"));
    }
    CHECK_ERR(load(temp.dir, "[package]\nname = \"std/app\"\n"));
    // `acme/extra` reads as the feature `extra` of `acme`: the message names the `dep:` form.
    const auto ambiguous = load(temp.dir, "[package]\nname = \"app\"\n[dependencies]\n"
                                          "\"acme/extra\" = { version = \"1\", optional = true }\n"
                                          "[features]\nmore = [\"acme/extra\"]\n");
    REQUIRE(!ambiguous);
    CHECK(ambiguous.error().message().contains("dep:acme/extra"));
}

TEST_CASE("scopes: two packages with one identifier are refused") {
    const TempDir temp;
    for (const auto& [dir, name] : {std::pair{"one", "acme/zlib"}, std::pair{"two", "acme_zlib"}}) {
        REQUIRE_OK(load(temp.dir / dir, std::format("[package]\nname = \"{}\"\n", name)));
    }
    const auto both =
        load(temp.dir / "app", "[package]\nname = \"app\"\n[dependencies]\n"
                               "\"acme/zlib\" = { path = \"../one\" }\nacme_zlib = { path = \"../two\" }\n");
    REQUIRE_OK(both);
    const auto resolved = resolve(*both, {});
    REQUIRE(!resolved);
    CHECK(resolved.error().message().contains("can't be used in one build: both are `acme_zlib`"));

    const auto one =
        load(temp.dir / "app", "[package]\nname = \"app\"\n[dependencies]\n\"acme/zlib\" = { path = \"../one\" }\n");
    REQUIRE_OK(one);
    const auto alone = resolve(*one, {});
    REQUIRE_OK(alone);
    CHECK(alone->find("acme/zlib") != nullptr);
    // cx.lock holds the whole name, and reads it back.
    const auto lock = fs::read_file(temp.dir / "app" / "cx.lock");
    REQUIRE_OK(lock);
    CHECK(lock->contains("name = \"acme/zlib\""));
    CHECK_OK(resolve(*one, {.locked = true}));
}

TEST_CASE("scopes: scopes.toml") {
    const auto scopes = registry::owners::parse_scopes("[scopes]\nacme = [\"team:core\", \"alice\"]\n", "scopes.toml");
    REQUIRE_OK(scopes);
    const auto again = registry::owners::parse_scopes(registry::owners::format_scopes(*scopes), "again");
    REQUIRE_OK(again);
    CHECK(*again == *scopes);
    CHECK_ERR(registry::owners::parse_scopes("[scopes]\nacme = \"alice\"\n", "s"));
    CHECK_ERR(registry::owners::parse_scopes("[scopes]\n\"a/b\" = [\"alice\"]\n", "s"));
    CHECK_ERR(registry::owners::parse_scopes("[scopes]\nstd = [\"alice\"]\n", "s"));

    const auto owners = registry::owners::parse_owners("[owners]\n\"acme/zlib\" = [\"bob\", \"alice\"]\n"
                                                       "zlib = [\"carol\"]\n",
                                                       "owners.toml");
    REQUIRE_OK(owners);
    CHECK_EQ(registry::owners::all_owners(*owners, *scopes, "acme/zlib"),
             (std::vector<std::string>{"alice", "bob", "team:core"}));
    CHECK_EQ(registry::owners::all_owners(*owners, *scopes, "acme/new"),
             (std::vector<std::string>{"alice", "team:core"}));
    CHECK_EQ(registry::owners::all_owners(*owners, *scopes, "zlib"), std::vector<std::string>{"carol"});
}

TEST_CASE("scopes: API paths") {
    const auto split = [](std::vector<std::string> parts) {
        const auto [name, rest] = registry::server::split_api_path(parts);
        std::string out = name;
        for (const auto& part : rest) {
            out += "|" + part;
        }
        return out;
    };
    CHECK_EQ(split({"zlib", "1.3.1"}), std::string{"zlib|1.3.1"});
    CHECK_EQ(split({"zlib", "1.3.1", "yank"}), std::string{"zlib|1.3.1|yank"});
    CHECK_EQ(split({"zlib", "owners"}), std::string{"zlib|owners"});
    CHECK_EQ(split({"acme", "zlib", "1.3.1"}), std::string{"acme/zlib|1.3.1"});
    CHECK_EQ(split({"acme", "zlib", "1.3.1", "yank"}), std::string{"acme/zlib|1.3.1|yank"});
    CHECK_EQ(split({"acme", "zlib", "owners"}), std::string{"acme/zlib|owners"});
}

TEST_CASE("scopes: only a scope's owners publish into it") {
    using registry::server::format_tokens;
    const TempDir temp;
    const auto root = temp.dir / "index";
    const auto private_dir = root / ".cx-registry";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    const std::vector<std::string> all{"publish", "yank", "owners"};
    const auto token = [&](const std::string& name, const std::string& user, std::vector<std::string> packages) {
        return registry::server::Token{.name = name,
                                       .sha256 = sha256_hex(name + "-token"),
                                       .scopes = all,
                                       .packages = std::move(packages),
                                       .user = user.empty() ? std::nullopt : std::optional{user}};
    };
    REQUIRE_OK(
        fs::write_file(private_dir / "tokens.toml",
                       format_tokens({token("alice", "alice", {}), token("bob", "bob", {}), token("carol", "carol", {}),
                                      token("literal", "", {"acme"}), token("glob", "", {"acme/*"})})));
    REQUIRE_OK(fs::write_file(private_dir / "users.toml",
                              "[[user]]\nname = \"alice\"\n[[user]]\nname = \"bob\"\n[[user]]\nname = \"carol\"\n"
                              "[[team]]\nname = \"core\"\nmembers = [\"carol\"]\n"));
    auto opened = registry::server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    const auto publish = [&](const std::string& who, const std::string& name, const std::string& version) {
        const auto body = upload(temp.dir, name, version);
        return body ? opened
                          ->handle(request("PUT", std::format("/api/v1/packages/{}/{}", name, version), who + "-token",
                                           *body))
                          .status
                    : -1;
    };
    // The scope doesn't exist yet; a first publish never creates one.
    CHECK_EQ(publish("alice", "acme/hello", "1.0.0"), 403);
    REQUIRE_OK(fs::write_file(private_dir / "scopes.toml", "[scopes]\nacme = [\"alice\", \"team:core\"]\n"));
    CHECK_EQ(publish("alice", "acme/hello", "1.0.0"), 201);
    CHECK_EQ(publish("bob", "acme/hello", "1.1.0"), 403);
    CHECK_EQ(publish("bob", "acme/other", "1.0.0"), 403);
    CHECK_EQ(publish("carol", "acme/hello", "1.1.0"), 201); // through the team
    CHECK(fs::exists(root / "scopes" / "acme" / "hello"));
    CHECK(fs::exists(root / "archives" / "acme.hello-1.0.0.tar.gz"));

    // A token limited to the package `acme` doesn't reach into the scope of that name.
    CHECK_EQ(publish("literal", "acme/hello", "1.2.0"), 403);
    CHECK_EQ(publish("glob", "acme/hello", "1.2.0"), 201);

    // Unscoped packages are as before: the first publish makes the owner.
    CHECK_EQ(publish("bob", "acme", "1.0.0"), 201);
    CHECK_EQ(publish("alice", "acme", "1.1.0"), 403);
}

TEST_CASE("scopes: a new project uses the scope in its paths and code") {
    const TempDir temp;
    const auto dir = temp.dir / "hello";
    REQUIRE_OK(scaffold(dir, {.name = "acme/hello", .library = true, .standard = std::nullopt, .init_git = false}));
    const auto m = load_manifest(dir);
    REQUIRE_OK(m);
    CHECK_EQ(m->name, std::string{"acme/hello"});
    const auto header = fs::read_file(dir / "include" / "acme" / "hello" / "hello.hpp");
    REQUIRE_OK(header);
    CHECK(header->contains("namespace acme::hello"));
}
