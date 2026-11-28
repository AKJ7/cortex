#include "test.hpp"

#include "cx/config/config.hpp"
#include "cx/config/credential.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <random>

using namespace cx;

namespace {

config::Layer layer(std::string origin, std::string_view text) {
    auto table = toml::parse(text);
    return {.origin = std::move(origin), .table = table ? std::move(*table) : toml::Table{}, .base = {}};
}

} // namespace

TEST_CASE("credential: providers and the helper protocol") {
    CHECK_EQ(credential::parse("my-helper  --flag x"), (credential::Provider{"my-helper", "--flag", "x"}));
    CHECK_OK(credential::check({"cx:token"}, "x"));
    CHECK_OK(credential::check({"cx:keychain"}, "x"));
    CHECK_OK(credential::check({"cx:token-from-stdout", "op", "read"}, "x"));
    CHECK_OK(credential::check({"/usr/local/bin/helper"}, "x"));
    CHECK_ERR(credential::check({}, "x"));
    CHECK_ERR(credential::check({"cx:tokens"}, "x"));
    CHECK_ERR(credential::check({"cx:token-from-stdout"}, "x"));
    CHECK_ERR(credential::check({"cx:keychain", "extra"}, "x"));

    const credential::Request request{.registry = "corp", .index_url = "https://cx.example.com"};
    CHECK_EQ(credential::protocol_input("get", request),
             "action=get\nregistry=corp\nindex-url=https://cx.example.com\n");
    CHECK_EQ(credential::protocol_input("store", request, "t0k"),
             "action=store\nregistry=corp\nindex-url=https://cx.example.com\ntoken=t0k\n");

    CHECK_EQ(credential::parse_token("note=x\ntoken=abc\r\n", false), std::optional<std::string>{"abc"});
    CHECK(!credential::parse_token("", false));
    CHECK(!credential::parse_token("abc\n", false));
    CHECK_EQ(credential::parse_token("\nabc  \n", true), std::optional<std::string>{"abc"});
}

TEST_CASE("credential: configured providers") {
    const auto c = config::merge({layer("user", "[registries.corp]\nindex = \"https://corp\"\n"
                                                "credential-provider = [\"cx:token-from-stdout\", \"op\", \"read x\"]\n"
                                                "[registry]\nglobal-credential-providers = [\"cx:keychain\", "
                                                "\"cx:token\"]\n")});
    REQUIRE_OK(c);
    CHECK_EQ(c->providers("corp"), (std::vector<std::vector<std::string>>{{"cx:token-from-stdout", "op", "read x"}}));
    CHECK_EQ(c->providers("other"), (std::vector<std::vector<std::string>>{{"cx:keychain"}, {"cx:token"}}));
    const auto defaults = config::merge({});
    REQUIRE_OK(defaults);
    CHECK_EQ(defaults->providers(std::nullopt), (std::vector<std::vector<std::string>>{{"cx:token"}}));

    CHECK_ERR(config::merge({layer("user", "[registries.corp]\ncredential-provider = \"cx:nope\"\n")}));
    CHECK_ERR(config::merge({layer("user", "[registry]\nglobal-credential-providers = \"cx:token\"\n")}));
    CHECK_ERR(config::merge({layer("user", "[registries.corp]\ncredential-provider = 3\n")}));
}

#ifndef _WIN32
TEST_CASE("credential: running providers") {
    // cx:token-from-stdout: the command's output is the token.
    const credential::Request request{.registry = "corp", .index_url = "https://corp"};
    const auto from_stdout = credential::get({"cx:token-from-stdout", "echo", "s3cret"}, request, {});
    REQUIRE_OK(from_stdout);
    CHECK_EQ(*from_stdout, std::optional<std::string>{"s3cret"});
    CHECK_ERR(credential::get({"cx:token-from-stdout", "false"}, request, {}));
    CHECK_ERR(credential::store({"cx:token-from-stdout", "echo"}, request, "x"));

    // A helper gets the request on stdin and answers `token=...`.
    std::random_device rd;
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
    const auto helper = dir / "helper.sh";
    const auto log = dir / "log";
    REQUIRE_OK(fs::write_file(helper, std::format("#!/bin/sh\ncat >> '{}'\n"
                                                  "case \"$1\" in get) echo token=from-helper ;; none) ;; "
                                                  "*) exit 3 ;; esac\n",
                                                  log.string())));
    std::filesystem::permissions(helper, std::filesystem::perms::owner_all, ec);
    const auto got = credential::get({helper.string(), "get"}, request, {});
    REQUIRE_OK(got);
    CHECK_EQ(*got, std::optional<std::string>{"from-helper"});
    const auto nothing = credential::get({helper.string(), "none"}, request, {});
    REQUIRE_OK(nothing);
    CHECK(!*nothing);
    const auto failed = credential::get({helper.string(), "fail"}, request, {});
    REQUIRE(!failed);
    CHECK(failed.error().message().find("exit code 3") != std::string::npos);
    const auto sent = fs::read_file(log);
    REQUIRE_OK(sent);
    CHECK(sent->starts_with("action=get\nregistry=corp\nindex-url=https://corp\n"));

    // Config::token asks the providers in order, once per run.
    const auto c = config::merge({layer("user", std::format("[registry]\nglobal-credential-providers = [\"{} none\", "
                                                            "\"{} get\"]\n",
                                                            helper.string(), helper.string()))});
    REQUIRE_OK(c);
    const auto token = c->token("corp");
    REQUIRE_OK(token);
    CHECK_EQ(*token, std::optional<std::string>{"from-helper"});
    (void)fs::remove_all(log);
    const auto again = c->token("corp");
    REQUIRE_OK(again);
    CHECK_EQ(*again, std::optional<std::string>{"from-helper"});
    CHECK(!fs::exists(log)); // answered from memory
    (void)fs::remove_all(dir);
}
#endif
