#pragma once

// A small HTTP(S) client over libcurl (built with mbedTLS, see cmake/Dependencies.cmake).

#include "cx/support/error.hpp"

#include <cstddef>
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
    /// "GET" (default) or "PUT"; a PUT sends `body` with `content_type`.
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

} // namespace cx::http
