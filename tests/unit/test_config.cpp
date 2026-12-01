#include "test.hpp"

#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest_edit.hpp"

#include <cstdlib>
#include <format>
#include <optional>
#include <string>

using namespace cx;

namespace {

config::Layer layer(std::string origin, std::string_view text, std::filesystem::path base = {}) {
    auto table = toml::parse(text);
    return {.origin = std::move(origin), .table = table ? std::move(*table) : toml::Table{}, .base = std::move(base)};
}

/// Sets an environment variable for the lifetime of the object, restoring it afterwards.
class ScopedEnv {
public:
    ScopedEnv(std::string name, const std::string& value) : name_(std::move(name)) {
        if (const char* old = std::getenv(name_.c_str())) {
            old_ = old;
        }
        set(value.c_str());
    }
    ~ScopedEnv() { set(old_ ? old_->c_str() : nullptr); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    void set(const char* value) {
#ifdef _WIN32
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            ::setenv(name_.c_str(), value, 1);
        } else {
            ::unsetenv(name_.c_str());
        }
#endif
    }

    std::string name_;
    std::optional<std::string> old_;
};

} // namespace

TEST_CASE("config: later files win and origins are tracked") {
    const auto c = config::merge({
        layer("user", "[registries]\ndefault = \"https://a.example\"\ninternal = \"https://i.example\"\n"
                      "[build]\njobs = 4\n"),
        layer("project", "[registries]\ndefault = \"https://b.example\"\n[net]\nretries = 5\n"),
    });
    REQUIRE_OK(c);
    const auto* def = c->find("registries.default");
    REQUIRE(def != nullptr);
    CHECK_EQ(def->value.as_string(), "https://b.example");
    CHECK_EQ(def->origin, "project");
    REQUIRE(c->find("registries.internal") != nullptr);
    CHECK_EQ(c->find("registries.internal")->origin, "user");
    CHECK_EQ(c->jobs(), std::optional<unsigned>{4});
    CHECK_EQ(c->retries(), 5U);
}

TEST_CASE("config: defaults when nothing is set") {
    const auto c = config::merge({});
    REQUIRE_OK(c);
    CHECK_EQ(c->retries(), 2U);
    CHECK(!c->jobs());
    CHECK(!c->color());
}

TEST_CASE("config: relative registry paths are relative to the file's project") {
    const auto c = config::merge({layer("project", "[registries]\nlocal = \"../index\"\nweb = \"https://x\"\n",
                                        "/work/project")});
    REQUIRE_OK(c);
    CHECK_EQ(c->find("registries.local")->value.as_string(),
             (std::filesystem::path{"/work/project"} / "../index").lexically_normal().string());
    CHECK_EQ(c->find("registries.web")->value.as_string(), "https://x");
}

TEST_CASE("config: unknown keys are warnings, wrong types are errors") {
    CHECK_OK(config::merge({layer("user", "[net]\nofline = true\n[extra]\nx = 1\n")}));
    const auto bad_type = config::merge({layer("user", "[build]\njobs = \"8\"\n")});
    REQUIRE(!bad_type);
    CHECK(bad_type.error().message().find("`build.jobs` must be an integer") != std::string::npos);
    const auto bad_value = config::merge({layer("my file", "[build]\njobs = 0\n")});
    REQUIRE(!bad_value);
    CHECK(bad_value.error().message().find("in my file") != std::string::npos);
    CHECK_ERR(config::merge({layer("user", "[term]\ncolor = \"sometimes\"\n")}));
    CHECK_ERR(config::merge({layer("user", "[registries]\n\"bad name\" = \"x\"\n")}));
}

TEST_CASE("config: credentials") {
    const auto c = config::merge({}, layer("creds", "[registries.internal]\ntoken = \"secret\"\n"));
    REQUIRE_OK(c);
    CHECK_EQ(*c->token("internal"), std::optional<std::string>{"secret"});
    CHECK(!*c->token(std::nullopt));
    CHECK_ERR(config::merge({}, layer("creds", "[registries]\ninternal = \"secret\"\n")));
}

TEST_CASE("config: environment variables win over the files") {
    const auto c = config::merge({layer("user", "[registries]\ndefault = \"https://file\"\nmy-reg = \"https://f2\"\n"
                                                "[net]\noffline = true\n")},
                                 layer("creds", "[registries.my-reg]\ntoken = \"from-file\"\n"));
    REQUIRE_OK(c);
    CHECK_EQ(*c->registry_url(std::nullopt), "https://file");
    {
        ScopedEnv registry{"CX_REGISTRY", "https://env"};
        ScopedEnv named{"CX_REGISTRY_MY_REG", "https://env2"};
        ScopedEnv token{"CX_TOKEN_MY_REG", "from-env"};
        ScopedEnv offline{"CX_OFFLINE", "0"};
        CHECK_EQ(*c->registry_url(std::nullopt), "https://env");
        CHECK_EQ(*c->registry_url("my-reg"), "https://env2");
        CHECK_EQ(*c->token("my-reg"), std::optional<std::string>{"from-env"});
        CHECK_EQ(c->offline(), std::optional<bool>{false});
        bool listed = false;
        for (const auto& item : config::list(*c)) {
            if (item.key == "registries.default") {
                listed = item.origin == "environment variable `CX_REGISTRY`";
            }
            CHECK(item.value.find("from-env") == std::string::npos);
            CHECK(item.value.find("from-file") == std::string::npos);
        }
        CHECK(listed);
    }
    CHECK_EQ(*c->token("my-reg"), std::optional<std::string>{"from-file"});
}

TEST_CASE("config: missing registries explain how to configure them") {
    const auto c = config::merge({});
    REQUIRE_OK(c);
    const auto named = c->registry_url("corp");
    REQUIRE(!named);
    CHECK(named.error().message().find("cx config set registries.corp <URL>") != std::string::npos);
    CHECK(named.error().message().find("CX_REGISTRY_CORP") != std::string::npos);
}

TEST_CASE("config: parse_setting") {
    CHECK(config::parse_setting("build.jobs", "8")->as_integer() == 8);
    CHECK(config::parse_setting("net.offline", "true")->as_bool());
    CHECK_EQ(config::parse_setting("registries.x", "https://y")->as_string(), "https://y");
    CHECK_ERR(config::parse_setting("build.jobs", "many"));
    CHECK_ERR(config::parse_setting("net.offline", "yes"));
    CHECK_ERR(config::parse_setting("bogus.key", "1"));
    CHECK_OK(config::check_key("token.internal"));
    CHECK_ERR(config::check_key("nope"));

    // build.artifact-keys is a list: as TOML, or comma-separated.
    const auto a = signing::format_public_key(signing::public_key(signing::generate()));
    const auto b = signing::format_public_key(signing::public_key(signing::generate()));
    CHECK_OK(config::check_key("build.artifact-keys"));
    for (const auto& text : {std::format("{}, {}", a, b), std::format("[\"{}\", \"{}\"]", a, b)}) {
        const auto keys = config::parse_setting("build.artifact-keys", text);
        REQUIRE_OK(keys);
        REQUIRE(keys->is_array());
        REQUIRE(keys->as_array().size() == 2u);
        CHECK_EQ(keys->as_array()[1].as_string(), b);
        CHECK_EQ(config::to_toml(*keys), std::format("[\"{}\", \"{}\"]", a, b));
    }
    CHECK_ERR(config::parse_setting("build.artifact-keys", "not-a-key"));
    CHECK_ERR(config::parse_setting("build.artifact-keys", "[\"ed25519:x\""));
    CHECK_ERR(config::parse_setting("build.artifact-keys", "[1]"));
}

TEST_CASE("config: values round-trip through to_toml") {
    CHECK_EQ(config::to_toml(toml::Value{std::string{"a\"b"}}), "\"a\\\"b\"");
    CHECK_EQ(config::to_toml(toml::Value{std::int64_t{3}}), "3");
    CHECK_EQ(config::display(toml::Value{true}), "true");
}

TEST_CASE("http: origins and redaction") {
    CHECK_EQ(http::origin_of("https://Example.com:443/index/x"), "https://example.com");
    CHECK_EQ(http::origin_of("http://user:pw@host:8080/a?b"), "http://host:8080");
    CHECK(http::same_origin("https://a.example/x", "https://a.example/y/z"));
    CHECK(!http::same_origin("https://a.example/x", "https://cdn.example/x"));
    CHECK(!http::same_origin("http://a.example/x", "https://a.example/x"));
    CHECK(!http::same_origin("file:///x", "file:///x"));
    CHECK_EQ(http::redact("token abc and abc", "abc"), "token <redacted> and <redacted>");
    CHECK_EQ(http::redact("nothing", ""), "nothing");
}

TEST_CASE("manifest_edit: generic entries") {
    const auto added = upsert_entry("", "registries.internal", "token", "\"t\"");
    REQUIRE_OK(added);
    CHECK_EQ(*added, "[registries.internal]\ntoken = \"t\"\n");
    const auto replaced = upsert_entry(*added, "registries.internal", "token", "\"u\"");
    REQUIRE_OK(replaced);
    CHECK_EQ(*replaced, "[registries.internal]\ntoken = \"u\"\n");
    CHECK_EQ(remove_entry(*replaced, "registries.internal", "token"),
             std::optional<std::string>{"[registries.internal]\n"});
    CHECK(!remove_entry(*replaced, "registries.other", "token"));
}
