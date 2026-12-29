/**
 * @file test_accounts.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx-registry`'s accounts through GitHub, and for the build results workers send it.
 */
#include "test.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/registry/accounts.hpp"
#include "cx/registry/checks.hpp"
#include "cx/registry/owners.hpp"
#include "cx/registry/server.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace cx;
using namespace cx::registry;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-accounts-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// GitHub, for one account.
struct GitHub {
    std::string id = "7";
    std::string login = "Ann-B";
    std::string created = "2020-01-01T00:00:00Z";
    std::vector<std::string> requests = {};

    accounts::Fetch fetch() {
        return [this](const http::Request& request) -> Result<http::Response> {
            requests.push_back(request.url + " " + request.body);
            if (request.url.ends_with("/login/oauth/access_token")) {
                return http::Response{.status = 200,
                                      .body = request.body.contains("&code=good&")
                                                  ? "access_token=gho_1&scope=read%3Aorg"
                                                  : "error=bad_verification_code"};
            }
            if (request.token != "gho_1") {
                return http::Response{.status = 401, .body = "{}"};
            }
            if (request.url.ends_with("/user")) {
                return http::Response{
                    .status = 200,
                    .body = std::format(R"({{"id": {}, "login": "{}", "created_at": "{}"}})", id, login, created)};
            }
            return http::Response{.status = 200,
                                  .body = R"([{"role": "admin", "state": "active", "organization": {"login": "Acme"}},
                            {"role": "member", "state": "active", "organization": {"login": "bigcorp"}}])"};
        };
    }
};

/// A browser: it keeps cookies and sends forms.
struct Browser {
    std::reference_wrapper<server::Registry> registry;
    std::map<std::string, std::string> cookies = {};

    server::HttpResponse send(const std::string& method, const std::string& url, const std::string& body = {}) {
        std::string jar;
        for (const auto& [name, value] : cookies) {
            jar += (jar.empty() ? "" : "; ") + name + "=" + value;
        }
        const auto question = url.find('?');
        auto response =
            registry.get().handle({.method = method,
                                   .target = url.substr(0, question),
                                   .query = question == std::string::npos ? std::string{} : url.substr(question + 1),
                                   .headers = {{"cookie", jar}},
                                   .body = body});
        for (const auto& [name, value] : response.headers) {
            if (name == "Set-Cookie") {
                const auto equals = value.find('=');
                cookies[value.substr(0, equals)] = value.substr(equals + 1, value.find(';') - equals - 1);
            }
        }
        return response;
    }

    /// Goes to GitHub and comes back.
    server::HttpResponse sign_in(const std::string& code = "good") {
        const auto to = location(send("GET", "/login"));
        return send("GET", "/login/callback?code=" + code + "&state=" + to.substr(to.rfind('=') + 1));
    }

    /// The hidden field every form of the account page has.
    std::string form() {
        const auto body = send("GET", "/account").body;
        constexpr std::string_view kField = "name=\"form\" value=\"";
        const auto at = body.find(kField);
        return at == std::string::npos ? std::string{} : "form=" + body.substr(at + kField.size(), 64);
    }

    static std::string location(const server::HttpResponse& response) {
        const auto it = std::ranges::find(response.headers, "Location", &std::pair<std::string, std::string>::first);
        return it == response.headers.end() ? std::string{} : it->second;
    }
};

Result<server::Registry> open(const std::filesystem::path& root, GitHub& github) {
    return fs::write_file(root / "config.toml",
                          "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"https://cx.example.com/api\"\n")
        .and_then([&] {
            return server::Registry::open({.root = root,
                                           .tokens_file = {},
                                           .github = accounts::Settings{.client_id = "app",
                                                                        .client_secret = "app-secret",
                                                                        .min_account_age = std::int64_t{30} * 86400,
                                                                        .scoped_only = true},
                                           .public_url = "https://cx.example.com",
                                           .fetch = github.fetch()});
        });
}

/// The secret a page shows for a new token.
std::string shown_token(const std::string& body) {
    constexpr std::string_view kBefore = "<pre><code>";
    const auto at = body.find(kBefore);
    return at == std::string::npos
               ? std::string{}
               : body.substr(at + kBefore.size(), body.find('<', at + kBefore.size()) - at - kBefore.size());
}

} // namespace

TEST_CASE("accounts: github.toml and accounts.toml") {
    const auto settings =
        accounts::parse_settings("client-id = \"abc\"\nmin-account-age = \"30d\"\nurl = \"https://git.corp/\"\n"
                                 "scoped-only = true\n",
                                 "f");
    REQUIRE_OK(settings);
    CHECK(settings->scoped_only);
    CHECK_EQ(settings->client_id, "abc");
    CHECK_EQ(settings->min_account_age, std::int64_t{30} * 86400);
    CHECK_EQ(settings->url, "https://git.corp");
    CHECK_EQ(settings->api, "https://api.github.com");
    CHECK_ERR(accounts::parse_settings("", "f"));
    CHECK_ERR(accounts::parse_settings("client-id = \"abc\"\nmin-account-age = \"soon\"\n", "f"));
    CHECK_ERR(accounts::parse_settings("client-id = \"abc\"\napi = \"ftp://x\"\n", "f"));

    const accounts::Links links{{"12", "bob"}, {"7", "ann"}};
    const auto read = accounts::parse_links(accounts::format_links(links), "f");
    REQUIRE_OK(read);
    CHECK(*read == links);
    CHECK_ERR(accounts::parse_links("[github]\nann = \"ann\"\n", "f"));
    CHECK_ERR(accounts::parse_links("[github]\n7 = \"../x\"\n", "f"));
}

TEST_CASE("accounts: who a GitHub account is") {
    const accounts::Settings settings{.client_id = "app", .min_account_age = 100};
    owners::Users users{.users = {"root", "Carl"}, .teams = {}};
    accounts::Links links;
    const auto sign_in = [&](std::string id, std::string login, std::int64_t created) {
        return accounts::sign_in({.id = std::move(id), .login = std::move(login), .created = created}, settings, 1000,
                                 users, links);
    };
    const auto ann = sign_in("7", "Ann", 0);
    REQUIRE_OK(ann);
    CHECK_EQ(ann->user, "ann");
    CHECK(ann->created);
    // The number is the account: a new GitHub name changes nothing, and the old name is not up for grabs.
    const auto renamed = sign_in("7", "Annabel", 0);
    REQUIRE_OK(renamed);
    CHECK_EQ(renamed->user, "ann");
    CHECK(!renamed->created);
    CHECK_ERR(sign_in("8", "ann", 0));
    // Users the administrator made are never handed over, however the name is spelled.
    CHECK_ERR(sign_in("9", "root", 0));
    CHECK_ERR(sign_in("9", "carl", 0));
    CHECK_ERR(sign_in("10", "new", 950)); // too young
    const auto digits = sign_in("11", "4ever", 0);
    REQUIRE_OK(digits);
    CHECK_EQ(digits->user, "gh-4ever");
    // A removed user stays removed.
    std::erase(users.users, "ann");
    CHECK_ERR(sign_in("7", "Ann", 0));
}

TEST_CASE("accounts: sessions and cookies") {
    accounts::Sessions sessions;
    const auto secret = sessions.start({.user = "ann", .login = "Ann", .claimable = {}, .form_token = {}}, 1000);
    CHECK_EQ(secret.size(), 64U);
    CHECK(sessions.find(secret, 1000).has_value());
    CHECK(!sessions.find("", 1000).has_value());
    CHECK(!sessions.find(secret, 1000 + accounts::Sessions::kLifetime).has_value());
    sessions.end(secret);
    CHECK(!sessions.find(secret, 1000).has_value());

    CHECK(accounts::cookie("a=1; cx_session=xyz; b=2", "cx_session") == std::optional<std::string>{"xyz"});
    CHECK(accounts::cookie("not_cx_session=1", "cx_session") == std::nullopt);
    CHECK(accounts::cookie("", "cx_session") == std::nullopt);
}

TEST_CASE("accounts: signing in, tokens and scopes on the website") {
    TempDir dir;
    GitHub github;
    auto registry = open(dir.path, github);
    REQUIRE_OK(registry);
    Browser browser{*registry};
    CHECK_EQ(Browser::location(browser.send("GET", "/account")), "/login");
    CHECK(browser.send("GET", "/").body.contains("Your account"));

    // GitHub is asked for the account, with the state of this browser only.
    const auto to = browser.send("GET", "/login");
    CHECK_EQ(to.status, 303);
    CHECK(Browser::location(to).starts_with("https://github.com/login/oauth/authorize?client_id=app"
                                            "&redirect_uri=https://cx.example.com/login/callback&scope=read:org"));
    CHECK_EQ(browser.send("GET", "/login/callback?code=good&state=other").status, 403);
    CHECK_EQ(Browser{*registry}.send("GET", "/login/callback?code=good&state=").status, 403);
    CHECK(github.requests.empty());
    CHECK_EQ(browser.sign_in("bad").status, 502);
    const auto back = browser.sign_in();
    CHECK_EQ(back.status, 303);
    const auto cookie = std::ranges::find(back.headers, "Set-Cookie", &std::pair<std::string, std::string>::first);
    REQUIRE(cookie != back.headers.end());
    CHECK(cookie->second.contains("HttpOnly; SameSite=Lax; Secure"));
    const auto users = owners::load_users(dir.path / ".cx-registry" / "users.toml");
    REQUIRE_OK(users);
    CHECK(users->has_user("ann-b"));

    // A form without the session's token could come from another website.
    CHECK_EQ(browser.send("POST", "/account/tokens", "name=ci&publish=on").status, 403);
    const auto form = browser.form();
    REQUIRE(form.size() == 69);
    CHECK_EQ(Browser{*registry}.send("POST", "/account/tokens", form + "&name=ci&publish=on").status, 403);
    CHECK_EQ(browser.send("POST", "/account/tokens", form + "&name=ci").status, 400); // may do nothing
    CHECK_EQ(browser.send("POST", "/account/tokens", form + "&name=..&publish=on").status, 400);
    CHECK_EQ(browser.send("POST", "/account/tokens", form + "&name=ci&publish=on&packages=%22%0A").status, 400);
    const auto made = browser.send("POST", "/account/tokens", form + "&name=ci&publish=on&check=on&packages=lib-*+x");
    CHECK_EQ(made.status, 200);
    const auto secret = shown_token(made.body);
    CHECK(!secret.empty());
    CHECK(!browser.send("GET", "/account").body.contains(secret)); // only once
    const auto tokens = server::load_tokens(dir.path / ".cx-registry" / "tokens.toml");
    REQUIRE_OK(tokens);
    REQUIRE(tokens->size() == 1);
    CHECK_EQ(tokens->front().name, "ann-b-ci");
    CHECK_EQ(tokens->front().sha256, sha256_hex(secret));
    CHECK_EQ(tokens->front().scopes, std::vector<std::string>{"publish"}); // never `check`
    CHECK_EQ(tokens->front().packages, (std::vector<std::string>{"lib-*", "x"}));
    CHECK(tokens->front().user == std::optional<std::string>{"ann-b"});
    CHECK_EQ(browser.send("POST", "/account/tokens", form + "&name=ci&publish=on").status, 409);

    // Scopes: the GitHub name and the organizations the visitor administers, once.
    CHECK_EQ(browser.send("POST", "/account/scopes", form + "&scope=bigcorp").status, 403);
    CHECK_EQ(browser.send("POST", "/account/scopes", form + "&scope=acme").status, 303);
    CHECK_EQ(browser.send("POST", "/account/scopes", form + "&scope=acme").status, 409);
    const auto scopes = owners::load_scopes(dir.path / ".cx-registry" / "scopes.toml");
    REQUIRE_OK(scopes);
    CHECK(owners::owns(*scopes, *users, "acme", "ann-b"));
    // Names without a scope are the administrator's here, and an unknown scope says where to claim it.
    const auto publish = [&](const std::string& name) {
        return registry->handle({.method = "PUT",
                                 .target = "/api/v1/packages/" + name + "/1.0.0",
                                 .headers = {{"authorization", "Bearer " + secret}},
                                 .body = "x"});
    };
    CHECK_EQ(publish("x").status, 403);
    CHECK(publish("x").body.contains("https://cx.example.com/account"));

    // Somebody else can neither see nor remove the token.
    GitHub other{.id = "8", .login = "bob"};
    auto same = open(dir.path, other);
    REQUIRE_OK(same);
    Browser bob{*same};
    CHECK_EQ(bob.sign_in().status, 303);
    CHECK(!bob.send("GET", "/account").body.contains("ann-b-ci"));
    CHECK_EQ(bob.send("POST", "/account/tokens/remove", bob.form() + "&name=ann-b-ci").status, 404);
    CHECK_EQ(bob.send("POST", "/account/scopes", bob.form() + "&scope=acme").status, 409);

    CHECK_EQ(browser.send("POST", "/account/tokens/remove", form + "&name=ann-b-ci").status, 303);
    CHECK_EQ(server::load_tokens(dir.path / ".cx-registry" / "tokens.toml")->size(), 0U);
    CHECK_EQ(Browser::location(browser.send("POST", "/logout", form)), "/");
    CHECK_EQ(Browser::location(browser.send("GET", "/account")), "/login");
    const auto log = fs::read_file(dir.path / ".cx-registry" / "log.toml");
    REQUIRE_OK(log);
    CHECK(log->contains("user-add"));
    CHECK(log->contains("scope-add"));
}

TEST_CASE("accounts: who gets none, and a registry without them") {
    TempDir dir;
    GitHub young{.created = time::format_rfc3339(time::system_now() - 86400)};
    auto registry = open(dir.path, young);
    REQUIRE_OK(registry);
    Browser browser{*registry};
    const auto refused = browser.sign_in();
    CHECK_EQ(refused.status, 403);
    CHECK(refused.body.contains("at least 30 days old"));
    CHECK(!fs::exists(dir.path / ".cx-registry" / "users.toml"));

    auto plain = server::Registry::open({.root = dir.path, .tokens_file = {}});
    REQUIRE_OK(plain);
    CHECK_EQ(Browser{*plain}.send("GET", "/login").status, 404);
    CHECK_EQ(Browser{*plain}.send("GET", "/account").status, 404);
}

TEST_CASE("registry checks: the queue of a platform, and results") {
    TempDir dir;
    const auto token = [](std::string name, std::vector<std::string> scopes, std::optional<std::string> user) {
        return server::Token{
            .name = name, .sha256 = sha256_hex(name + "-secret"), .scopes = std::move(scopes), .user = std::move(user)};
    };
    const std::string sum = "checksum = \"sha256:" + std::string(64, '0') + "\"\n";
    REQUIRE_OK(fs::write_file(dir.path / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    REQUIRE_OK(fs::write_file(dir.path / "3" / "p" / "pkg",
                              "[[version]]\nversion = \"1.0.0\"\npublished = \"2026-01-02T00:00:00Z\"\n" + sum +
                                  "\n[[version]]\nversion = \"1.1.0\"\npublished = \"2026-01-01T00:00:00Z\"\n" + sum +
                                  "\n[[version]]\nversion = \"1.2.0\"\nyanked = true\n" + sum));
    REQUIRE_OK(fs::write_file(dir.path / "wi" / "nl" / "winlib",
                              "[[version]]\nversion = \"0.1.0\"\nplatforms = [\"cfg(windows)\"]\n" + sum));
    REQUIRE_OK(fs::write_file(dir.path / ".cx-registry" / "users.toml",
                              owners::format_users({.users = {"ann"}, .teams = {}})));
    REQUIRE_OK(
        fs::write_file(dir.path / ".cx-registry" / "tokens.toml",
                       server::format_tokens({token("worker", {"check"}, std::nullopt), token("ann", {"check"}, "ann"),
                                              token("ci", {"publish"}, std::nullopt)})));
    auto registry = server::Registry::open({.root = dir.path, .tokens_file = {}});
    REQUIRE_OK(registry);
    const auto send = [&](const std::string& method, const std::string& target, const std::string& who,
                          const std::string& query, const std::string& body) {
        return registry->handle({.method = method,
                                 .target = target,
                                 .query = query,
                                 .headers = {{"authorization", "Bearer " + who + "-secret"}},
                                 .body = body});
    };
    const auto pending = [&](const std::string& platform) {
        return send("GET", "/api/v1/checks/pending", "worker", "platform=" + platform, "").body;
    };
    // The oldest first, without yanked versions and those for other platforms.
    CHECK_EQ(pending("linux-x86_64"), "[[version]]\nname = \"pkg\"\nversion = \"1.1.0\"\n"
                                      "[[version]]\nname = \"pkg\"\nversion = \"1.0.0\"\n");
    CHECK(pending("windows-x86_64").contains("winlib"));
    CHECK(pending("x86_64-pc-windows-msvc").contains("winlib"));
    CHECK_EQ(send("GET", "/api/v1/checks/pending", "worker", "", "").status, 400);
    CHECK_EQ(send("GET", "/api/v1/checks/pending", "ci", "platform=linux-x86_64", "").status, 403);

    const std::string ok = "platform = \"linux-x86_64\"\nok = true\n";
    const std::string url = "/api/v1/packages/pkg/1.1.0/check";
    CHECK_EQ(send("PUT", url, "nobody", "", ok).status, 401);
    CHECK_EQ(send("PUT", url, "ci", "", ok).status, 403);
    CHECK_EQ(send("PUT", url, "ann", "", ok).status, 403); // a publisher doesn't vouch for a package
    CHECK_EQ(send("PUT", url, "worker", "", "ok = true\n").status, 400);
    CHECK_EQ(send("PUT", url, "worker", "", "platform = \"<b>\"\nok = true\n").status, 400);
    CHECK_EQ(send("PUT", "/api/v1/packages/pkg/9.0.0/check", "worker", "", ok).status, 404);
    CHECK_EQ(send("PUT", url, "worker", "", ok).status, 200);
    CHECK_EQ(pending("linux-x86_64"), "[[version]]\nname = \"pkg\"\nversion = \"1.0.0\"\n");
    CHECK(pending("macos-aarch64").contains("1.1.0")); // another platform's queue
    const auto checks = load_checks(dir.path);
    REQUIRE_OK(checks);
    REQUIRE(checks->size() == 1);
    CHECK(checks->front().ok);
    CHECK(registry->handle({.method = "GET", .target = "/packages/pkg/", .headers = {}, .body = {}})
              .body.contains("linux-x86_64"));
}
