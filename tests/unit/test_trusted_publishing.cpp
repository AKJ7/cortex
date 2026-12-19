/**
 * @file test_trusted_publishing.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of trusted publishing: JWTs, RS256, the trust file, matching claims and the registry's exchange.
 */
#include "test.hpp"

#include "cx/config/credential.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/jwt.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/server.hpp"
#include "cx/registry/trusted_publishing.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <system_error>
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
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/**
 * A GitHub-style identity token for `octo-org/mylib`'s `release.yml` in environment `release`, audience
 * `cx-registry.test`, valid from 1700000000 to 4102444800, signed by the key below (as in
 * tests/fixtures/trusted-publishing/).
 */
constexpr std::string_view kToken =
    "eyJhbGciOiJSUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6ImN4LXRlc3Qta2V5In0.eyJpc3MiOiJodHRwczovL3Rva2VuLmFjdGlv"
    "bnMuZ2l0aHVidXNlcmNvbnRlbnQuY29tIiwiYXVkIjoiY3gtcmVnaXN0cnkudGVzdCIsInN1YiI6InJlcG86b2N0by1vcmcvbXls"
    "aWI6ZW52aXJvbm1lbnQ6cmVsZWFzZSIsInJlcG9zaXRvcnkiOiJvY3RvLW9yZy9teWxpYiIsInJlcG9zaXRvcnlfb3duZXIiOiJv"
    "Y3RvLW9yZyIsImpvYl93b3JrZmxvd19yZWYiOiJvY3RvLW9yZy9teWxpYi8uZ2l0aHViL3dvcmtmbG93cy9yZWxlYXNlLnltbEBy"
    "ZWZzL3RhZ3MvdjEuMC4wIiwid29ya2Zsb3dfcmVmIjoib2N0by1vcmcvbXlsaWIvLmdpdGh1Yi93b3JrZmxvd3MvcmVsZWFzZS55"
    "bWxAcmVmcy90YWdzL3YxLjAuMCIsImVudmlyb25tZW50IjoicmVsZWFzZSIsInJlZiI6InJlZnMvdGFncy92MS4wLjAiLCJpYXQi"
    "OjE3MDAwMDAwMDAsIm5iZiI6MTcwMDAwMDAwMCwiZXhwIjo0MTAyNDQ0ODAwfQ.X7uj56lD4njQJhky7aT875DD4g4Cuq4Ai4gjF"
    "KMS0tuq4XO6DvsjXrvvbF94CKFH7wk2fL0-8bikv2BujVMestWCqeJ1Ew0cSHP1CT0jJ_CVJkZxx2e_zAOcMqo61mU3FqxCr9dyJ"
    "_WB8BMYttBL1mLItgeBljf5gsQNfcC4nxgHMTtPATGNXchVfz-7Exc5wyBuDoj9MoGP8dJS73ardX9KxobyaJhnq2OrbsjVwIMzA"
    "HFSnTxzSolaggYKqTr1_w_iltX2Po91fwUkmHpJefc3Mjga83OUkaUsB-69QC0THXXe6p8jKH09CV2R2ZTHXMfpXiBciLsiN1skg"
    "ZmdvA";

/** The JWK set with the token's key, `cx-test-key`. */
constexpr std::string_view kJwks =
    "{\"keys\":[{\"kty\":\"RSA\",\"alg\":\"RS256\",\"use\":\"sig\",\"kid\":\"cx-test-key\",\"n\":\"u8R5RE"
    "VeqqbUUDIDeQhiHu28SltbXn5fbXHAwvRhQ2_vdVrJMPW3GeTQjerUpXMa3hajDLeZOxLp9cQRUHy0jIWDViX-q5hI2cwDK54BPF"
    "C-r3wd9WGC1t58QhobYBc3QW6HDPnILXMCP6Z91gXPmo1DgXGwFWegoVDM2j2s7MuW_clt6-IrSGCRAt-hhYC0DKZqIMFF03umW3"
    "FSUMRnpop9iz0HhxWtRJ4np8cf3wv3Rmw-CrPz1-FJGv0oXc8NPizG7d3IuMnJN77hHcDAhpVqo_0t6NI9aatpCAckV8rXcUn8j7"
    "S4TdPQFJAp0J9V4HpeXTrinfeN80ep8JBDjw\",\"e\":\"AQAB\"}]}";

constexpr std::int64_t kNow = 1800000000;

trusted::Settings settings(trusted::Entry entry) {
    return {.audience = "cx-registry.test", .jwks = {}, .entries = {std::move(entry)}};
}

trusted::Entry mylib() {
    return {.package = "mylib", .repository = "octo-org/mylib", .workflow = "release.yml", .environment = "release"};
}

/** The token with one character of its signature changed (not the last: its low bits are padding). */
std::string tampered() {
    std::string text{kToken};
    auto& c = text[text.size() - 10];
    c = c == 'A' ? 'B' : 'A';
    return text;
}

} // namespace

TEST_CASE("jwt: base64url and parsing") {
    CHECK_EQ(jwt::base64url_encode("\xfb\xff"), "-_8");
    CHECK_EQ(jwt::base64url_decode("-_8").value_or(""), "\xfb\xff");
    CHECK_EQ(jwt::base64url_decode(jwt::base64url_encode("hello world")).value_or(""), "hello world");
    CHECK_ERR(jwt::base64url_decode("a+b/"));
    CHECK_ERR(jwt::base64url_decode("abcde"));
    const auto token = jwt::parse(kToken);
    REQUIRE_OK(token);
    CHECK_EQ(token->claim("repository"), std::optional<std::string>{"octo-org/mylib"});
    CHECK_EQ(token->number("exp"), std::optional<std::int64_t>{4102444800});
    CHECK(!token->claim("missing"));
    CHECK_EQ(token->signature.size(), 256U);
    CHECK_ERR(jwt::parse("only.two"));
    CHECK_ERR(jwt::parse("a.b.c.d"));
    CHECK_ERR(jwt::parse("e30.bm90IGpzb24.AA")); // the payload isn't JSON
    const auto keys = jwt::parse_jwks(kJwks);
    REQUIRE_OK(keys);
    REQUIRE(keys->size() == 1);
    CHECK_EQ(keys->front().id, "cx-test-key");
    CHECK_EQ(keys->front().n.size(), 256U);
    CHECK_ERR(jwt::parse_jwks("{}"));
    // Other key types are skipped.
    const auto ec = jwt::parse_jwks(R"({"keys":[{"kty":"EC","kid":"x"}]})");
    REQUIRE_OK(ec);
    CHECK(ec->empty());
}

TEST_CASE("jwt: RS256 signatures") {
    if (!jwt::rs256_available()) {
        return; // built without mbedTLS (Windows)
    }
    const auto keys = jwt::parse_jwks(kJwks);
    REQUIRE_OK(keys);
    const auto token = jwt::parse(kToken);
    REQUIRE_OK(token);
    CHECK_OK(jwt::verify(*token, *keys));
    const auto bad = jwt::parse(tampered());
    REQUIRE_OK(bad);
    const auto refused = jwt::verify(*bad, *keys);
    REQUIRE(!refused);
    CHECK(refused.error().message().contains("signature is not valid"));
    auto other = *keys;
    other.front().id = "another-key";
    const auto unknown = jwt::verify(*token, other);
    REQUIRE(!unknown);
    CHECK(unknown.error().message().contains("no key `cx-test-key`"));
    // `alg: none` (or anything but RS256) is never accepted.
    const auto none = jwt::parse(
        std::format("{}.{}.", jwt::base64url_encode(R"({"alg":"none"})"), jwt::base64url_encode(R"({"iss":"x"})")));
    REQUIRE_OK(none);
    CHECK_ERR(jwt::verify(*none, *keys));
}

TEST_CASE("trusted publishing: matching the token's claims") {
    const auto token = jwt::parse(kToken);
    REQUIRE_OK(token);
    const auto matched = trusted::match(*token, settings(mylib()), kNow);
    REQUIRE_OK(matched);
    CHECK_EQ(*matched, std::vector<std::string>{"mylib"});
    // Without an environment requirement, any environment does.
    auto any_environment = mylib();
    any_environment.environment.reset();
    CHECK_OK(trusted::match(*token, settings(any_environment), kNow));
    const auto refused = [&](trusted::Settings s, std::int64_t now, std::string_view why) {
        const auto result = trusted::match(*token, s, now);
        REQUIRE(!result);
        CHECK(result.error().message().contains(why));
    };
    auto wrong = mylib();
    wrong.repository = "octo-org/other";
    refused(settings(wrong), kNow, "it is from `octo-org/mylib`, not `octo-org/other`");
    wrong = mylib();
    wrong.workflow = "ci.yml";
    refused(settings(wrong), kNow, "its workflow is `octo-org/mylib/.github/workflows/release.yml`, not `ci.yml`");
    wrong = mylib();
    wrong.environment = "staging";
    refused(settings(wrong), kNow, "it runs in environment `release`, not `staging`");
    wrong = mylib();
    wrong.issuer = "https://gitlab.example.com";
    refused(settings(wrong), kNow, "no package trusts identities from `https://token.actions.githubusercontent.com`");
    auto other_audience = settings(mylib());
    other_audience.audience = "registry.example.com";
    refused(other_audience, kNow, "its audience isn't `registry.example.com`");
    refused(settings(mylib()), 4102444800 + 3600, "the token has expired");
    refused(settings(mylib()), 1600000000, "the token is not valid yet");
    auto unset = settings(mylib());
    unset.audience.reset();
    refused(unset, kNow, "not set up");
    CHECK_EQ(trusted::identity(*token), "github:octo-org/mylib release.yml (environment release)");
}

TEST_CASE("trusted publishing: the trust file") {
    trusted::Settings s{.audience = "cx.example.com",
                        .jwks = {{"https://token.actions.githubusercontent.com", "/etc/jwks.json"}},
                        .entries = {{.package = "zlib", .repository = "a/zlib", .workflow = "r.yml"},
                                    {.package = "fmt",
                                     .issuer = "https://ghes.example.com/_services/token",
                                     .repository = "a/fmt",
                                     .workflow = "release.yml",
                                     .environment = "pypi"}}};
    const auto text = trusted::format(s);
    CHECK(text.contains("audience = \"cx.example.com\"\n"));
    CHECK(text.find("package = \"fmt\"") < text.find("package = \"zlib\""));
    const auto parsed = trusted::parse(text, "test");
    REQUIRE_OK(parsed);
    CHECK_EQ(trusted::format(*parsed), text);
    CHECK_EQ(parsed->entries.front().issuer, "https://ghes.example.com/_services/token");
    CHECK_EQ(parsed->entries.back().issuer, std::string{trusted::kGitHubIssuer});
    CHECK_ERR(trusted::parse("[[trust]]\npackage = \"x\"\n", "test"));
    CHECK_OK(credential::check({"cx:trusted-publishing"}, "test"));
    CHECK_ERR(credential::check({"cx:trusted-publishing", "x"}, "test"));
    // It gives no token to anything but `cx publish`.
    const auto none = credential::get({"cx:trusted-publishing"}, {.registry = "default", .index_url = ""}, {});
    REQUIRE_OK(none);
    CHECK(!none->has_value());
}

TEST_CASE("trusted publishing: cx-registry trades an identity token for a publish token") {
    if (!jwt::rs256_available()) {
        return;
    }
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    REQUIRE_OK(fs::write_file(dir.path / "jwks.json", std::string{kJwks}));
    auto trust = settings(mylib());
    trust.jwks.emplace(std::string{trusted::kGitHubIssuer}, (dir.path / "jwks.json").string());
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    auto& reg = *opened;
    const auto exchange = [&](std::string_view token) {
        return reg.handle({.method = "POST",
                           .target = "/api/v1/trusted-publishing/token",
                           .headers = {},
                           .body = json::Value{json::Object{{"token", std::string{token}}}}.dump()});
    };
    // Not set up yet.
    CHECK_EQ(exchange(kToken).status, 404);
    REQUIRE_OK(fs::write_file(root / ".cx-registry" / "trusted-publishing.toml", trusted::format(trust)));
    CHECK_EQ(
        reg.handle({.method = "GET", .target = "/api/v1/trusted-publishing/token", .headers = {}, .body = {}}).status,
        405);
    CHECK_EQ(exchange("not a token").status, 400);
    CHECK_EQ(exchange(tampered()).status, 403);
    const auto answer = exchange(kToken);
    REQUIRE(answer.status == 200);
    const auto doc = json::parse(answer.body);
    REQUIRE_OK(doc);
    const auto* issued = doc->find("token");
    REQUIRE(issued != nullptr && issued->as_string() != nullptr);
    CHECK(issued->as_string()->starts_with("cxtp_"));

    // The token publishes the trusted package, and nothing else.
    const auto publish = [&](std::string name, const std::string& token) {
        const auto src = dir.path / name;
        (void)fs::write_file(src / "cx.toml", std::format("[package]\nname = \"{}\"\nversion = \"1.0.0\"\n"
                                                          "description = \"d\"\nlicense = \"MIT\"\n",
                                                          name));
        (void)fs::write_file(src / "include" / name / "x.hpp", "inline int x() { return 1; }\n");
        auto manifest = load_manifest(src);
        auto archive = manifest.and_then([&](const Manifest& m) { return build_archive(m, src / "target"); });
        auto entry = archive.and_then([&](const PackageArchive& a) {
            return make_index_entry(*manifest, a.checksum, "x", [](const std::optional<std::string>&) {
                return Result<std::string>{std::string{"x"}};
            });
        });
        if (!entry) {
            return 0;
        }
        return reg
            .handle({.method = "PUT",
                     .target = std::format("/api/v1/packages/{}/1.0.0", name),
                     .headers = {{"authorization", "Bearer " + token}},
                     .body = upload_body(serialize_index_version(*entry), *archive)})
            .status;
    };
    CHECK_EQ(publish("other", *issued->as_string()), 403);
    CHECK_EQ(publish("mylib", "cxtp_forged"), 401);
    CHECK_EQ(publish("mylib", *issued->as_string()), 201);
    const auto log = fs::read_file(root / ".cx-registry" / "log.toml");
    REQUIRE_OK(log);
    CHECK(log->contains("trusted publishing: github:octo-org/mylib release.yml (environment release)"));
}
