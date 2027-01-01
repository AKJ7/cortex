/**
 * @file s3_storage.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief A registry's public files in an S3 object store (AWS S3, Cloudflare R2, MinIO, Garage, ...).
 *
 * Objects are addressed by path (`<endpoint>/<bucket>/<key>`), which every such store understands. The
 * bucket can also be what clients read from, through a CDN: it holds the whole static index.
 */
#pragma once

#include "cx/fetch/http.hpp"
#include "cx/registry/storage.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/** @brief Where the bucket is, and how to sign requests to it. */
struct S3Options {
    /** Without a final slash, e.g. `https://s3.eu-central-1.amazonaws.com`. */
    std::string endpoint;
    std::string bucket;
    /** Before every key: empty, or a directory with a final slash (`index/`). */
    std::string prefix = {};
    http::S3Credentials credentials;
};

/** Sends a request; tests pass their own. */
using HttpFetch = std::function<Result<http::Response>(const http::Request&)>;

/**
 * @brief Reads `s3://<bucket>[/<prefix>]`.
 *
 * @param url The text
 * @param options Where the bucket and prefix are written
 * @return Nothing, or an error for another kind of URL or a bucket name S3 doesn't allow
 */
Result<void> parse_s3_url(std::string_view url, S3Options& options);

/** @brief One answer to "list the objects". */
struct S3Listing {
    std::vector<std::string> keys;
    /** Continues the list; nullopt when this is all of it. */
    std::optional<std::string> next = std::nullopt;
};

/**
 * @brief Reads a `ListObjectsV2` answer.
 *
 * @param xml The body
 * @return The keys and how to go on, or an error for anything else
 */
Result<S3Listing> parse_s3_listing(std::string_view xml);

/** @brief The files of an index in a bucket. */
class S3Storage final : public Storage {
public:
    /**
     * @param options The bucket
     * @param fetch Sends the requests
     */
    explicit S3Storage(S3Options options, HttpFetch fetch = http::get)
        : options_(std::move(options)), fetch_(std::move(fetch)) {}

    [[nodiscard]] Result<std::optional<std::string>> read(const std::string& key) const override;
    Result<void> write(const std::string& key, std::string_view bytes) override;
    [[nodiscard]] Result<std::optional<std::uint64_t>> size(const std::string& key) const override;
    [[nodiscard]] Result<std::vector<std::string>> list() const override;

private:
    [[nodiscard]] http::Request request(std::string method, const std::string& key) const;

    S3Options options_;
    HttpFetch fetch_;
};

} // namespace cx::registry
