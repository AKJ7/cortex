/**
 * @file test_s3_storage.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx-registry`'s files in an S3 object store.
 */
#include "test.hpp"

#include "cx/registry/s3_storage.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace cx;
using namespace cx::registry;

namespace {

S3Options options() {
    S3Options out{.endpoint = "https://s3.example.com", .bucket = {}, .credentials = {}};
    (void)parse_s3_url("s3://packages/index/", out);
    out.credentials = {.region = "eu-central-1", .access_key = "key", .secret_key = "secret"};
    return out;
}

http::Response answer(long status, std::string body = {}) { return {.status = status, .body = std::move(body)}; }

} // namespace

TEST_CASE("s3 storage: s3:// URLs") {
    S3Options out{.endpoint = {}, .bucket = {}, .credentials = {}};
    REQUIRE_OK(parse_s3_url("s3://my-bucket", out));
    CHECK_EQ(out.bucket, "my-bucket");
    CHECK_EQ(out.prefix, "");
    REQUIRE_OK(parse_s3_url("s3://my-bucket/a/b/", out));
    CHECK_EQ(out.prefix, "a/b/");
    CHECK_ERR(parse_s3_url("https://my-bucket", out));
    CHECK_ERR(parse_s3_url("s3://", out));
    CHECK_ERR(parse_s3_url("s3://My_Bucket", out));
}

TEST_CASE("s3 storage: reading, writing and sizes") {
    std::vector<http::Request> seen;
    http::Response next = answer(404);
    S3Storage storage{options(), [&](const http::Request& request) -> Result<http::Response> {
                          seen.push_back(request);
                          return next;
                      }};
    const auto missing = storage.read("fm/t/fmt");
    REQUIRE_OK(missing);
    CHECK(!missing->has_value());
    CHECK_EQ(seen.back().url, "https://s3.example.com/packages/index/fm/t/fmt");
    CHECK(seen.back().s3.has_value());
    const auto no_size = storage.size("fm/t/fmt");
    REQUIRE_OK(no_size);
    CHECK(!no_size->has_value());
    CHECK_EQ(seen.back().method, "HEAD");

    next = answer(200, "text");
    CHECK_EQ(storage.read("a b+c").value_or(std::nullopt).value_or(""), "text");
    CHECK_EQ(seen.back().url, "https://s3.example.com/packages/index/a%20b%2Bc");
    REQUIRE_OK(storage.write("archives/pkg-1.0.0.tar.gz", "bytes"));
    CHECK_EQ(seen.back().method, "PUT");
    CHECK_EQ(seen.back().body, "bytes");
    CHECK_EQ(seen.back().content_type, "application/gzip");
    next.length = 42;
    CHECK(storage.size("x").value_or(0) == std::optional<std::uint64_t>{42});

    // An outage is never "there is no such package".
    next = answer(503, "<Error><Message>Slow down &amp; wait</Message></Error>");
    const auto down = storage.read("fm/t/fmt");
    REQUIRE(!down.has_value());
    CHECK(down.error().message().contains("HTTP 503: Slow down & wait"));
    CHECK_ERR(storage.size("fm/t/fmt"));
    CHECK_ERR(storage.write("fm/t/fmt", ""));
    CHECK_ERR(storage.list());
}

TEST_CASE("s3 storage: lists of several pages") {
    std::vector<std::string> urls;
    S3Storage storage{options(), [&](const http::Request& request) -> Result<http::Response> {
                          urls.push_back(request.url);
                          return answer(200, urls.size() == 1
                                                 ? "<ListBucketResult><IsTruncated>true</IsTruncated>"
                                                   "<NextContinuationToken>a/b=</NextContinuationToken>"
                                                   "<Contents><Key>index/search.toml</Key></Contents>"
                                                   "<Contents><Key>index/.cx-registry/tokens.toml</Key></Contents>"
                                                   "</ListBucketResult>"
                                                 : "<ListBucketResult><Contents><Key>index/fm/t/fmt</Key></Contents>"
                                                   "<Contents><Key>index/a&amp;b</Key></Contents></ListBucketResult>");
                      }};
    const auto keys = storage.list();
    REQUIRE_OK(keys);
    CHECK_EQ(*keys, (std::vector<std::string>{"a&b", "fm/t/fmt", "search.toml"}));
    REQUIRE(urls.size() == 2);
    CHECK_EQ(urls[0], "https://s3.example.com/packages?list-type=2&prefix=index%2F");
    CHECK_EQ(urls[1], "https://s3.example.com/packages?continuation-token=a%2Fb%3D&list-type=2&prefix=index%2F");

    CHECK_ERR(parse_s3_listing("<html>sign in</html>"));
    CHECK_ERR(parse_s3_listing("<ListBucketResult><Contents></Contents></ListBucketResult>"));
    CHECK_ERR(parse_s3_listing("<ListBucketResult><IsTruncated>true</IsTruncated></ListBucketResult>"));
}
