/**
 * @file test_owners.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for package owners on `cx-registry` (roadmap 42).
 */
#include "test.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/owners.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/server.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>

using namespace cx;
using namespace cx::registry;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void put_le32(std::string& out, std::size_t value) {
    for (int i = 0; i < 4; ++i) {
        out += static_cast<char>((value >> (8 * i)) & 0xFFU);
    }
}

server::HttpRequest request(std::string method, std::string target, const std::string& token, std::string body = {}) {
    server::HttpRequest r{
        .method = std::move(method), .target = std::move(target), .headers = {}, .body = std::move(body)};
    if (!token.empty()) {
        r.headers.emplace("authorization", "Bearer " + token);
    }
    return r;
}

/// The upload body of `pkg` at `version`, built in `dir`.
Result<std::string> upload(const std::filesystem::path& dir, std::string_view version) {
    const auto src = dir / std::format("pkg-{}", version);
    return fs::write_file(src / "cx.toml", std::format("[package]\nname = \"pkg\"\nversion = \"{}\"\n"
                                                       "description = \"d\"\nlicense = \"MIT\"\n",
                                                       version))
        .and_then(
            [&] { return fs::write_file(src / "include" / "pkg" / "pkg.hpp", "inline int pkg() { return 1; }\n"); })
        .and_then([&] { return load_manifest(src); })
        .and_then([&](const Manifest& manifest) {
            return build_archive(manifest, src / "target").and_then([&](const PackageArchive& archive) {
                const auto url_of = [](const std::optional<std::string>&) -> Result<std::string> {
                    return std::string{"x"};
                };
                return make_index_entry(manifest, archive.checksum, "x", url_of).transform([&](const IndexVersion& e) {
                    const auto entry = serialize_index_version(e);
                    std::string body;
                    put_le32(body, entry.size());
                    body += entry;
                    put_le32(body, archive.bytes.size());
                    body += archive.bytes;
                    return body;
                });
            });
        });
}

} // namespace

TEST_CASE("owners: users, teams and owners files") {
    const auto users = owners::parse_users("[[user]]\nname = \"alice\"\n[[user]]\nname = \"carol\"\n"
                                           "[[team]]\nname = \"infra\"\nmembers = [\"carol\"]\n",
                                           "users.toml");
    REQUIRE_OK(users);
    CHECK(users->has_user("alice"));
    REQUIRE(users->find_team("infra") != nullptr);
    const auto again = owners::parse_users(owners::format_users(*users), "again");
    REQUIRE_OK(again);
    CHECK_EQ(owners::format_users(*again), owners::format_users(*users));
    CHECK_ERR(owners::parse_users("[[team]]\nname = \"t\"\nmembers = [\"nobody\"]\n", "u"));
    CHECK_ERR(owners::parse_users("[[user]]\nname = \"bad name\"\n", "u"));
    CHECK_ERR(owners::parse_users("[[user]]\nname = 3\n", "u"));
    CHECK_ERR(owners::parse_users("user = \"alice\"\n", "u"));

    const auto table = owners::parse_owners("[owners]\npkg = [\"team:infra\", \"alice\"]\nother = []\n", "owners.toml");
    REQUIRE_OK(table);
    CHECK(table->at("pkg") == (std::vector<std::string>{"alice", "team:infra"}));
    const auto round = owners::parse_owners(owners::format_owners(*table), "again");
    REQUIRE_OK(round);
    CHECK(*round == *table);
    CHECK_ERR(owners::parse_owners("[owners]\npkg = \"alice\"\n", "o"));

    // Directly, through a team, not at all, and not once removed.
    CHECK(owners::owns(*table, *users, "pkg", "alice"));
    CHECK(owners::owns(*table, *users, "pkg", "carol"));
    CHECK(!owners::owns(*table, *users, "other", "alice"));
    CHECK(!owners::owns(*table, *users, "missing", "alice"));
    auto removed = *users;
    std::erase(removed.users, std::string{"alice"});
    CHECK(!owners::owns(*table, removed, "pkg", "alice"));

    CHECK_OK(owners::check_owner(*users, "team:infra"));
    CHECK_ERR(owners::check_owner(*users, "team:nope"));
    CHECK_ERR(owners::check_owner(*users, "dave"));
    CHECK_EQ(owners::parse_owner_list("owners = [\"a\", \"b\"]\n")->size(), std::size_t{2});
    CHECK_ERR(owners::parse_owner_list("owners = []\n"));
    CHECK_OK(owners::parse_owner_list("owners = []\n", true));
    CHECK_EQ(owners::format_event(
                 {.action = "publish", .package = "pkg", .detail = "1.0.0", .user = "alice", .token = "laptop"},
                 "2026-12-06T10:00:00Z"),
             std::string{"\n[[event]]\ntime = \"2026-12-06T10:00:00Z\"\naction = \"publish\"\npackage = \"pkg\"\n"
                         "detail = \"1.0.0\"\nuser = \"alice\"\ntoken = \"laptop\"\n"});
}

TEST_CASE("owners: publishing, yanking and changing owners through the server") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    const std::string alice = "alice-token";
    const std::string bob = "bob-token";
    const std::string carol = "carol-token";
    const std::string legacy = "legacy-token";
    const std::vector<std::string> all{"publish", "yank", "owners"};
    REQUIRE_OK(fs::write_file(
        root / ".cx-registry" / "tokens.toml",
        server::format_tokens(
            {{.name = "alice", .sha256 = sha256_hex(alice), .scopes = all, .packages = {}, .user = "alice"},
             {.name = "bob", .sha256 = sha256_hex(bob), .scopes = all, .packages = {}, .user = "bob"},
             {.name = "carol", .sha256 = sha256_hex(carol), .scopes = all, .packages = {}, .user = "carol"},
             {.name = "ci", .sha256 = sha256_hex(legacy), .scopes = {"publish", "yank"}, .packages = {}}})));
    REQUIRE_OK(fs::write_file(root / ".cx-registry" / "users.toml",
                              "[[user]]\nname = \"alice\"\n[[user]]\nname = \"bob\"\n[[user]]\nname = \"carol\"\n"
                              "[[team]]\nname = \"infra\"\nmembers = [\"carol\"]\n"));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    auto& reg = *opened;
    const auto v1 = upload(dir.path, "1.0.0");
    const auto v2 = upload(dir.path, "2.0.0");
    const auto v3 = upload(dir.path, "3.0.0");
    REQUIRE_OK(v1);
    REQUIRE_OK(v2);
    REQUIRE_OK(v3);
    const std::string owners_url = "/api/v1/packages/pkg/owners";

    // The first publish makes alice the only owner; bob may not publish.
    CHECK_EQ(reg.handle(request("PUT", "/api/v1/packages/pkg/1.0.0", alice, *v1)).status, 201);
    const auto listed = reg.handle(request("GET", owners_url, ""));
    CHECK_EQ(listed.status, 200);
    CHECK_EQ(listed.body, std::string{"owners = [\"alice\"]\n"});
    const auto refused = reg.handle(request("PUT", "/api/v1/packages/pkg/2.0.0", bob, *v2));
    CHECK_EQ(refused.status, 403);
    CHECK(refused.body.find("`bob` is not an owner of `pkg`") != std::string::npos);
    CHECK_EQ(reg.handle(request("PUT", owners_url, bob, "owners = [\"bob\"]\n")).status, 403);

    // alice adds bob and the team; carol (in infra) may yank.
    CHECK_EQ(reg.handle(request("PUT", owners_url, alice, "owners = [\"bob\", \"team:infra\"]\n")).status, 200);
    CHECK_EQ(reg.handle(request("PUT", "/api/v1/packages/pkg/2.0.0", bob, *v2)).status, 201);
    CHECK_EQ(reg.handle(request("PUT", "/api/v1/packages/pkg/1.0.0/yank", carol)).status, 200);
    CHECK_EQ(reg.handle(request("PUT", owners_url, alice, "owners = [\"dave\"]\n")).status, 400);
    CHECK_EQ(reg.handle(request("PUT", owners_url, alice, "owners = [\"team:nope\"]\n")).status, 400);

    // Removed owners lose access; the last owner stays.
    CHECK_EQ(reg.handle(request("DELETE", owners_url, alice, "owners = [\"bob\", \"team:infra\"]\n")).status, 200);
    CHECK_EQ(reg.handle(request("PUT", "/api/v1/packages/pkg/1.0.0/unyank", carol)).status, 403);
    CHECK_EQ(reg.handle(request("DELETE", owners_url, alice, "owners = [\"alice\"]\n")).status, 409);
    CHECK_EQ(reg.handle(request("DELETE", owners_url, alice, "owners = [\"bob\"]\n")).status, 404);

    // Tokens without a user: as before for publishing, never for owners.
    CHECK_EQ(reg.handle(request("PUT", "/api/v1/packages/pkg/3.0.0", legacy, *v3)).status, 201);
    CHECK_EQ(reg.handle(request("PUT", owners_url, legacy, "owners = [\"bob\"]\n")).status, 403);
    CHECK_EQ(reg.handle(request("GET", "/api/v1/packages/nothere/owners", "")).status, 404);
    CHECK_EQ(reg.handle(request("GET", "/.cx-registry/owners.toml", "")).status, 404);

    const auto log = fs::read_file(root / ".cx-registry" / "log.toml");
    REQUIRE_OK(log);
    CHECK(log->find("action = \"publish\"\npackage = \"pkg\"\ndetail = \"1.0.0\"\nuser = \"alice\"") !=
          std::string::npos);
    CHECK(log->find("action = \"yank\"") != std::string::npos);
    CHECK(log->find("action = \"owner-remove\"") != std::string::npos);
    CHECK(log->find("detail = \"3.0.0\"\ntoken = \"ci\"") != std::string::npos);
}

TEST_CASE("owners: a package published before owners existed") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    const std::string legacy = "legacy-token";
    const std::string alice = "alice-token";
    REQUIRE_OK(fs::write_file(
        root / ".cx-registry" / "tokens.toml",
        server::format_tokens({{.name = "ci", .sha256 = sha256_hex(legacy), .scopes = {"publish"}, .packages = {}},
                               {.name = "alice",
                                .sha256 = sha256_hex(alice),
                                .scopes = {"publish", "yank", "owners"},
                                .packages = {},
                                .user = "alice"}})));
    REQUIRE_OK(fs::write_file(root / ".cx-registry" / "users.toml", "[[user]]\nname = \"alice\"\n"));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    const auto v1 = upload(dir.path, "1.0.0");
    const auto v2 = upload(dir.path, "2.0.0");
    REQUIRE_OK(v1);
    REQUIRE_OK(v2);
    CHECK_EQ(opened->handle(request("PUT", "/api/v1/packages/pkg/1.0.0", legacy, *v1)).status, 201);
    // Nobody owns it, so a user can't claim it: only the administrator can give it owners.
    const auto claimed = opened->handle(request("PUT", "/api/v1/packages/pkg/2.0.0", alice, *v2));
    CHECK_EQ(claimed.status, 403);
    CHECK(claimed.body.find("cx-registry owner add") != std::string::npos);
}
