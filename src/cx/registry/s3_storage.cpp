/**
 * @file s3_storage.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The S3 requests behind a registry's files. libcurl signs them.
 */
#include "cx/registry/s3_storage.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <utility>

namespace cx::registry {
namespace {

/// Percent-encodes everything S3 wants encoded in a signed request; `keep` stays as it is.
std::string encode(std::string_view text, std::string_view keep = {}) {
    std::string out;
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || std::string_view{"-_.~"}.contains(c) ||
            keep.contains(c)) {
            out += c;
        } else {
            out += std::format("%{:02X}", static_cast<unsigned>(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

/// The text of the first `<tag>` in `xml`, with the five XML entities decoded.
std::optional<std::string> element(std::string_view xml, std::string_view tag) {
    const auto open = std::format("<{}>", tag);
    const auto begin = xml.find(open);
    const auto end = begin == std::string_view::npos ? begin : xml.find(std::format("</{}>", tag), begin);
    if (end == std::string_view::npos) {
        return std::nullopt;
    }
    const auto raw = xml.substr(begin + open.size(), end - begin - open.size());
    static constexpr std::array<std::pair<std::string_view, char>, 5> kEntities{
        {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}}};
    std::string out;
    for (std::size_t at = 0; at < raw.size();) {
        // Not `const auto*`: MSVC's array iterators aren't pointers.
        const auto entity =
            std::ranges::find_if(kEntities, [&](const auto& e) { return raw.substr(at).starts_with(e.first); });
        if (entity == kEntities.end()) {
            out += raw[at++];
        } else {
            out += entity->second;
            at += entity->first.size();
        }
    }
    return out;
}

/// What the store answered, with the reason it gives.
Error store_error(std::string_view action, const std::string& what, const http::Response& response) {
    const auto message = element(response.body, "Message");
    return Error{std::format("could not {} `{}` in the object store: HTTP {}{}", action, what, response.status,
                             message ? ": " + *message : std::string{}),
                 ErrorKind::Network};
}

} // namespace

Result<void> parse_s3_url(std::string_view url, S3Options& options) {
    constexpr std::string_view kScheme = "s3://";
    if (!url.starts_with(kScheme)) {
        return fail("`{}` is not an object store; write `s3://<BUCKET>` or `s3://<BUCKET>/<PREFIX>`", url);
    }
    url.remove_prefix(kScheme.size());
    const auto slash = std::min(url.find('/'), url.size());
    const auto bucket = url.substr(0, slash);
    const bool valid = bucket.size() >= 3 && bucket.size() <= 63 && std::ranges::all_of(bucket, [](char c) {
                           return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
                       });
    if (!valid) {
        return fail("`{}` is not a bucket name (3 to 63 lowercase letters, digits, `-` and `.`)", bucket);
    }
    auto prefix = url.substr(std::min(slash + 1, url.size()));
    while (prefix.ends_with('/')) {
        prefix.remove_suffix(1);
    }
    options.bucket = bucket;
    options.prefix = prefix.empty() ? std::string{} : std::string{prefix} + "/";
    return {};
}

Result<S3Listing> parse_s3_listing(std::string_view xml) {
    if (!xml.contains("<ListBucketResult")) {
        return fail("the object store's answer is not a list of objects");
    }
    S3Listing out;
    constexpr std::string_view kEnd = "</Contents>";
    for (std::size_t at = 0; (at = xml.find("<Contents>", at)) != std::string_view::npos;) {
        const auto end = xml.find(kEnd, at);
        const auto key = end == std::string_view::npos ? std::nullopt : element(xml.substr(at, end - at), "Key");
        if (!key) {
            return fail("the object store listed an object without a key");
        }
        out.keys.push_back(*key);
        at = end + kEnd.size();
    }
    if (element(xml, "IsTruncated") == "true") {
        out.next = element(xml, "NextContinuationToken");
        if (!out.next || out.next->empty()) {
            return fail("the object store's list is incomplete, but doesn't say how to go on");
        }
    }
    return out;
}

http::Request S3Storage::request(std::string method, const std::string& key) const {
    return {.url = std::format("{}/{}/{}", options_.endpoint, options_.bucket, encode(options_.prefix + key, "/")),
            .method = std::move(method),
            .s3 = options_.credentials};
}

Result<std::optional<std::string>> S3Storage::read(const std::string& key) const {
    return fetch_(request("GET", key)).and_then([&](http::Response response) -> Result<std::optional<std::string>> {
        if (response.status == 404) {
            return std::optional<std::string>{};
        }
        if (!response.ok()) {
            return std::unexpected(store_error("read", key, response));
        }
        return std::optional{std::move(response.body)};
    });
}

Result<void> S3Storage::write(const std::string& key, std::string_view bytes) {
    auto put = request("PUT", key);
    put.body = bytes;
    // Clients behind a CDN get what the server itself would answer.
    put.content_type = key.ends_with(".gz") ? "application/gzip" : "text/plain; charset=utf-8";
    return fetch_(put).and_then([&](const http::Response& response) -> Result<void> {
        if (!response.ok()) {
            return std::unexpected(store_error("write", key, response));
        }
        return {};
    });
}

Result<std::optional<std::uint64_t>> S3Storage::size(const std::string& key) const {
    return fetch_(request("HEAD", key))
        .and_then([&](const http::Response& response) -> Result<std::optional<std::uint64_t>> {
            if (response.status == 404) {
                return std::optional<std::uint64_t>{};
            }
            if (!response.ok()) {
                return std::unexpected(store_error("find", key, response));
            }
            return std::optional{response.length.value_or(0)};
        });
}

Result<std::vector<std::string>> S3Storage::list() const {
    std::vector<std::string> out;
    std::optional<std::string> next;
    do {
        auto get = request("GET", "");
        // The parameters in alphabetical order, as the signature wants them.
        get.url = std::format("{}/{}?{}list-type=2&prefix={}", options_.endpoint, options_.bucket,
                              next ? std::format("continuation-token={}&", encode(*next)) : std::string{},
                              encode(options_.prefix));
        auto page = fetch_(get).and_then([&](const http::Response& response) -> Result<S3Listing> {
            if (!response.ok()) {
                return std::unexpected(store_error("list", options_.bucket, response));
            }
            return parse_s3_listing(response.body);
        });
        if (!page) {
            return forward_error(page);
        }
        for (const auto& key : page->keys) {
            if (!key.starts_with(options_.prefix)) {
                continue;
            }
            auto name = key.substr(options_.prefix.size());
            // Never the server's own files, should someone have copied a whole registry there.
            if (!name.empty() && !name.starts_with('.') && !name.contains("/.") && !name.ends_with('/')) {
                out.push_back(std::move(name));
            }
        }
        next = std::move(page->next);
    } while (next);
    std::ranges::sort(out);
    return out;
}

} // namespace cx::registry
