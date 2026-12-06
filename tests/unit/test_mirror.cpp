/**
 * @file test_mirror.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for registry mirrors: configuration, identity, archive URLs and tokens (roadmap 47).
 */
#include "test.hpp"

#include "cx/config/config.hpp"
#include "cx/formats/toml.hpp"
#include "cx/registry/index.hpp"
#include "cx/support/fs.hpp"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

config::Layer layer(std::string origin, std::string_view text) {
    auto table = toml::parse(text);
    return {.origin = std::move(origin), .table = table ? std::move(*table) : toml::Table{}};
}

/// Sets an environment variable for the lifetime of the object.
class ScopedEnv {
public:
    ScopedEnv(std::string name, const std::string& value) : name_(std::move(name)) {
#ifdef _WIN32
        _putenv_s(name_.c_str(), value.c_str());
#else
        ::setenv(name_.c_str(), value.c_str(), 1);
#endif
    }
    ~ScopedEnv() {
#ifdef _WIN32
        _putenv_s(name_.c_str(), "");
#else
        ::unsetenv(name_.c_str());
#endif
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string name_;
};

registry::IndexVersion entry(std::string checksum, std::optional<std::string> url = std::nullopt) {
    registry::IndexVersion v;
    v.version = *Version::parse("1.2.0");
    v.checksum = std::move(checksum);
    v.url = std::move(url);
    return v;
}

} // namespace

TEST_CASE("mirror: configuration and its precedence") {
    const auto c = config::merge({
        layer("user", "[registries.default]\nindex = \"https://index.example\"\n"
                      "mirror = \"https://user-mirror.example/cx\"\nmirror-archives = false\n"),
        layer("project", "[registries.default]\nmirror = \"https://project-mirror.example/cx\"\n"
                         "[registries.internal]\nindex = \"https://i.example\"\n"),
    });
    REQUIRE_OK(c);
    // The project file replaces the URL, while `mirror-archives` stays the user file's.
    auto mirror = c->mirror(std::nullopt);
    REQUIRE(mirror.has_value());
    CHECK_EQ(mirror->url, std::string{"https://project-mirror.example/cx"});
    CHECK(!mirror->archives);
    CHECK_EQ(mirror->origin, std::string{"project"});
    CHECK(!c->mirror(std::string{"internal"}).has_value());
    // The registry's identity doesn't move.
    CHECK_EQ(*c->registry_url(std::nullopt), std::string{"https://index.example"});
    {
        const ScopedEnv env{"CX_REGISTRY_MIRROR", "https://env-mirror.example"};
        mirror = c->mirror(std::nullopt);
        REQUIRE(mirror.has_value());
        CHECK_EQ(mirror->url, std::string{"https://env-mirror.example"});
        CHECK_EQ(mirror->origin, std::string{"environment variable `CX_REGISTRY_MIRROR`"});
    }
    {
        const ScopedEnv env{"CX_REGISTRY_MIRROR_INTERNAL", "/srv/mirror"};
        mirror = c->mirror(std::string{"internal"});
        REQUIRE(mirror.has_value());
        CHECK_EQ(mirror->url, std::string{"/srv/mirror"});
        CHECK(mirror->archives);
    }
    // `cx config list` shows the mirror next to the registry.
    bool listed = false;
    for (const auto& item : config::list(*c)) {
        if (item.key == "registries.default.mirror") {
            listed = item.value == "\"https://project-mirror.example/cx\"" && item.origin == "project";
        }
    }
    CHECK(listed);
    CHECK_OK(config::check_key("registries.default.mirror"));
    CHECK_ERR(config::parse_setting("registries.default.mirror", "https://m.example"));
}

TEST_CASE("mirror: invalid settings") {
    CHECK_ERR(config::merge({layer("f", "[registries.default]\nmirror = \"ftp://m.example\"\n")}));
    CHECK_ERR(config::merge({layer("f", "[registries.default]\nmirror = \"\"\n")}));
    CHECK_ERR(config::merge({layer("f", "[registries.default]\nmirror-archives = \"yes\"\n")}));
    CHECK_ERR(config::merge({layer("f", "[registries.default]\nmirror-credential-provider = \"cx:nope\"\n")}));
    CHECK_OK(config::merge({layer("f", "[registries.default]\nmirror = \"file:///srv/m\"\n"
                                       "mirror-credential-provider = \"cx:keychain\"\n")}));
}

TEST_CASE("mirror: files and archives come from the mirror, the identity stays the index") {
    TempDir dir;
    const auto mirror = dir.path / "mirror";
    REQUIRE_OK(fs::write_file(mirror / "config.toml",
                              "dl = \"https://index.example/archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    REQUIRE_OK(fs::write_file(mirror / registry::index_path("zlib"),
                              "[[version]]\nversion = \"1.2.0\"\nchecksum = \"sha256:ab12\"\n"));
    // An HTTPS registry whose mirror is a directory: nothing here touches the network.
    auto index = registry::Index::open("https://index.example", std::nullopt, {}, {},
                                       registry::IndexMirror{.url = mirror.string()});
    REQUIRE_OK(index);
    CHECK_EQ(index->source_id(), std::string{"registry+https://index.example"});
    CHECK_EQ(index->mirror(), std::optional<std::string>{mirror.string()});
    CHECK(index->local_root().empty()); // publishing never writes into a mirror
    // A relative `api` belongs to the registry, not to the mirror.
    CHECK_EQ(index->api(), std::optional<std::string>{"https://index.example/api"});
    const auto versions = index->versions("zlib");
    REQUIRE_OK(versions);
    REQUIRE((*versions)->size() == 1u);

    // The registry's own archives keep their path under the mirror; others go by checksum.
    CHECK_EQ(index->archive_location("zlib", entry("sha256:ab12")), (mirror / "archives/zlib-1.2.0.tar.gz").string());
    CHECK_EQ(index->archive_location("fmt", entry("sha256:cd34", "https://github.com/fmt/fmt-1.2.0.zip")),
             (mirror / "archives/cd34").string());
    CHECK_EQ(index->archive_location("fmt", entry("sha256:cd34", "archives/fmt.zip")),
             (mirror / "archives/fmt.zip").string());

    // mirror-archives = false: only the index comes from the mirror.
    auto index_only = registry::Index::open("https://index.example", std::nullopt, {}, {},
                                            registry::IndexMirror{.url = mirror.string(), .archives = false});
    REQUIRE_OK(index_only);
    CHECK_EQ(index_only->archive_location("zlib", entry("sha256:ab12")),
             std::string{"https://index.example/archives/zlib-1.2.0.tar.gz"});
    CHECK_EQ(index_only->archive_location("fmt", entry("sha256:cd34", "archives/fmt.zip")),
             std::string{"https://index.example/archives/fmt.zip"});
}

TEST_CASE("mirror: tokens go only where they belong") {
    TempDir dir;
    const auto upstream = dir.path / "upstream";
    REQUIRE_OK(fs::write_file(upstream / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    // An HTTPS registry mirrored to a directory (no network): its token is for its host only.
    const auto mirror = dir.path / "mirror";
    REQUIRE_OK(fs::write_file(mirror / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    int asked = 0;
    auto index = registry::Index::open(
        "https://index.example", std::nullopt,
        [&]() -> Result<std::optional<std::string>> {
            ++asked;
            return std::optional<std::string>{"registry-token"};
        },
        {}, registry::IndexMirror{.url = mirror.string()});
    REQUIRE_OK(index);
    const auto to_registry = index->request("https://index.example/archives/x.tar.gz");
    REQUIRE_OK(to_registry);
    CHECK_EQ(to_registry->token, std::optional<std::string>{"registry-token"});
    const auto elsewhere = index->request("https://other.example/x.tar.gz");
    REQUIRE_OK(elsewhere);
    CHECK(!elsewhere->token.has_value());
    CHECK_EQ(asked, 1);
    // Without a mirror, a local registry opens as before, and its directory is where publishing writes.
    auto plain = registry::Index::open(upstream.string());
    REQUIRE_OK(plain);
    CHECK_EQ(plain->local_root(), upstream);
    CHECK(!plain->mirror().has_value());
    CHECK_EQ(plain->archive_location("zlib", entry("sha256:ab12")), (upstream / "archives/zlib-1.2.0.tar.gz").string());
}
