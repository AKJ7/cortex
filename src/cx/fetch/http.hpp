/**
 * @file http.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief A small HTTP(S) client over libcurl.
 */
#pragma once

// A small HTTP(S) client over libcurl (built with mbedTLS, see cmake/Dependencies.cmake).

#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::http {

struct Request {
    std::string url;
    // Validators from an earlier response; the server answers 304 if nothing changed.
    std::optional<std::string> etag = std::nullopt;
    std::optional<std::string> last_modified = std::nullopt;
    /// Sent as `Authorization: Bearer <token>`. curl drops it on redirects to another
    /// host. It never appears in messages or verbose output.
    std::optional<std::string> token = std::nullopt;
    /// "GET" (default), "PUT", "POST" or "DELETE"; all but GET send `body` with `content_type`.
    std::string method = "GET";
    std::string body = {};
    std::string content_type = "application/octet-stream";
};

struct Response {
    long status = 0; // 200, 304, 404, ...
    std::string body;
    std::optional<std::string> etag;
    std::optional<std::string> last_modified;

    [[nodiscard]] bool ok() const { return status >= 200 && status < 300; }
    [[nodiscard]] bool not_modified() const { return status == 304; }
};

/// `--offline` / CX_OFFLINE: never touch the network; use caches or fail.
void set_offline(bool offline);
bool offline();

/// Whether `url` is an http:// or https:// URL.
bool is_http_url(std::string_view url);

/// "https://host:port" of an http(s) URL (lower-cased), or "" for anything else.
std::string origin_of(std::string_view url);

/// Whether two http(s) URLs have the same scheme, host and port.
bool same_origin(std::string_view a, std::string_view b);

/// Replaces every occurrence of `secret` in `text` with `<redacted>`.
std::string redact(std::string text, std::string_view secret);

/// Performs a request. Only transport failures (DNS, TLS, timeouts...) are errors; HTTP
/// error statuses are returned in Response::status for the caller to interpret.
/// Transport failures and 5xx/429 answers are retried `net.retries` times (default 2).
Result<Response> get(const Request& request);

/// Performs several GETs concurrently (at most `parallel` at a time). The results
/// are in the same order as the requests.
std::vector<Result<Response>> get_all(const std::vector<Request>& requests, std::size_t parallel = 8);

/** Called while a download runs: bytes received so far, and the total (0 while unknown). */
using Progress = std::function<void(std::uint64_t received, std::uint64_t total)>;

/**
 * @brief The result of `download`: the status, and for a 2xx answer the body's size and SHA-256.
 */
struct Downloaded {
    long status = 0;
    std::uint64_t size = 0;
    std::string sha256;

    [[nodiscard]] bool ok() const { return status >= 200 && status < 300; }
};

/**
 * @brief Downloads `request.url` into `file`, streaming, for bodies too large for memory.
 *
 * The body is hashed while it is written. Retried like `get`, from the start, so `file`
 * only ever holds one attempt's body; an error status leaves it empty.
 *
 * @param request The GET request
 * @param file Where the body is written (replaced)
 * @param progress Called as bytes arrive, or empty
 * @return The status with the body's size and SHA-256, or an error for transport failures,
 *         offline mode, or a file that can't be written
 */
Result<Downloaded> download(const Request& request, const std::filesystem::path& file, const Progress& progress = {});

} // namespace cx::http
