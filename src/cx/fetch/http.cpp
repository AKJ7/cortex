/**
 * @file http.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The libcurl client: single, parallel and streamed requests.
 */
#include "cx/fetch/http.hpp"

#include "cx/config/config.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <thread>

#include <curl/curl.h>

namespace cx::http {
namespace {

/// curl_global_init must run once, before any other curl call.
bool ensure_global_init() {
    static const bool ok = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    return ok;
}

struct EasyDeleter {
    void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
};

/// The CA bundle to use when curl's built-in one doesn't exist. A release binary is
/// linked statically on one Linux distribution and keeps that distribution's path, but
/// others keep the bundle elsewhere (the same list as Go's crypto/x509). "" means
/// curl's own default is fine (always on Windows, where curl uses Schannel).
const std::string& fallback_ca_bundle() {
    static const std::string bundle = [] {
#ifdef _WIN32
        return std::string{};
#else
        std::unique_ptr<CURL, EasyDeleter> probe{curl_easy_init()};
        char* built_in = nullptr;
        if (probe == nullptr || (curl_easy_getinfo(probe.get(), CURLINFO_CAINFO, &built_in) == CURLE_OK &&
                                 built_in != nullptr && fs::is_regular_file(built_in))) {
            return std::string{};
        }
        for (const char* candidate : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                      "/etc/ssl/ca-bundle.pem", "/etc/pki/tls/cacert.pem",
                                      "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", "/etc/ssl/cert.pem"}) {
            if (fs::is_regular_file(candidate)) {
                return std::string{candidate};
            }
        }
        return std::string{};
#endif
    }();
    return bundle;
}
struct ListDeleter {
    void operator()(curl_slist* list) const { curl_slist_free_all(list); }
};
struct MultiDeleter {
    void operator()(CURLM* handle) const { curl_multi_cleanup(handle); }
};

/// Everything one transfer needs to stay alive while curl runs it.
struct Transfer {
    std::unique_ptr<CURL, EasyDeleter> easy;
    std::unique_ptr<curl_slist, ListDeleter> headers;
    std::string user_agent;
    char error[CURL_ERROR_SIZE] = {};
    Response response;
    std::string url;
    std::string method;
    std::string body;
    /// A download (http::download): a successful answer's body goes here instead.
    std::ofstream* file = nullptr;
    Sha256* hash = nullptr;
    std::uint64_t received = 0;
    bool write_failed = false;
    const Progress* progress = nullptr;
};

std::size_t on_body(char* data, std::size_t size, std::size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const std::string_view bytes{data, size * count};
    long status = 0;
    if (t->file != nullptr && (curl_easy_getinfo(t->easy.get(), CURLINFO_RESPONSE_CODE, &status), status / 100 == 2)) {
        t->file->write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!*t->file) {
            t->write_failed = true;
            return 0; // makes curl stop with CURLE_WRITE_ERROR
        }
        t->hash->update(bytes);
        t->received += bytes.size();
        return bytes.size();
    }
    t->response.body.append(bytes);
    return bytes.size();
}

int on_progress(void* user, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t) {
    const auto* t = static_cast<Transfer*>(user);
    if (t->progress != nullptr && *t->progress) {
        (*t->progress)(static_cast<std::uint64_t>(std::max<curl_off_t>(now, 0)),
                       static_cast<std::uint64_t>(std::max<curl_off_t>(total, 0)));
    }
    return 0;
}

/// Picks ETag and Last-Modified out of the response headers.
std::size_t on_header(char* data, std::size_t size, std::size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    std::string_view line{data, size * count};
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) {
        // A status line: a new response starts (e.g. after a redirect), so forget earlier validators.
        if (line.starts_with("HTTP/")) {
            t->response.etag.reset();
            t->response.last_modified.reset();
        }
        return size * count;
    }
    std::string name{line.substr(0, colon)};
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    auto value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ')) {
        value.remove_suffix(1);
    }
    if (name == "etag") {
        t->response.etag = std::string{value};
    } else if (name == "last-modified") {
        t->response.last_modified = std::string{value};
    }
    return size * count;
}

Result<std::unique_ptr<Transfer>> prepare(const Request& request) {
    if (!ensure_global_init()) {
        return fail("could not initialize libcurl");
    }
    auto t = std::make_unique<Transfer>();
    t->easy.reset(curl_easy_init());
    if (!t->easy) {
        return fail("could not create an HTTP request for `{}`", request.url);
    }
    t->url = request.url;
    t->method = request.method;
    t->body = request.body;
    t->user_agent = std::format("cx/{}", kVersion);
    CURL* e = t->easy.get();
    curl_easy_setopt(e, CURLOPT_URL, t->url.c_str());
    curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(e, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(e, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(e, CURLOPT_USERAGENT, t->user_agent.c_str());
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 30L);
    // Give up on a transfer that stays below 10 bytes/s for a minute.
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_LIMIT, 10L);
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, t->error);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, t.get());
    curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(e, CURLOPT_HEADERDATA, t.get());
    // Credentials stay with the host they are meant for, even across redirects.
    curl_easy_setopt(e, CURLOPT_UNRESTRICTED_AUTH, 0L);
    const bool sends_body = t->method == "PUT" || t->method == "POST" || t->method == "DELETE";
    if (sends_body) {
        curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, t->method.c_str());
        curl_easy_setopt(e, CURLOPT_POSTFIELDS, t->body.data());
        curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(t->body.size()));
    } else if (t->method == "HEAD") {
        curl_easy_setopt(e, CURLOPT_NOBODY, 1L);
    } else if (t->method != "GET") {
        return fail("internal error: unsupported HTTP method `{}`", t->method);
    }
    if (request.s3) {
        curl_easy_setopt(e, CURLOPT_AWS_SIGV4, std::format("aws:amz:{}:s3", request.s3->region).c_str());
        curl_easy_setopt(e, CURLOPT_USERNAME, request.s3->access_key.c_str());
        curl_easy_setopt(e, CURLOPT_PASSWORD, request.s3->secret_key.c_str());
    }
    // The CA bundle is detected when curl is built; SSL_CERT_FILE overrides it, as for OpenSSL.
    if (const char* ca = std::getenv("SSL_CERT_FILE"); ca != nullptr && *ca != '\0') {
        curl_easy_setopt(e, CURLOPT_CAINFO, ca);
    } else if (const auto& fallback = fallback_ca_bundle(); !fallback.empty()) {
        curl_easy_setopt(e, CURLOPT_CAINFO, fallback.c_str());
    }

    curl_slist* headers = nullptr;
    if (request.etag) {
        headers = curl_slist_append(headers, std::format("If-None-Match: {}", *request.etag).c_str());
    }
    if (request.last_modified) {
        headers = curl_slist_append(headers, std::format("If-Modified-Since: {}", *request.last_modified).c_str());
    }
    if (request.token) {
        headers = curl_slist_append(headers, std::format("Authorization: Bearer {}", *request.token).c_str());
    }
    if (sends_body) {
        headers = curl_slist_append(headers, std::format("Content-Type: {}", request.content_type).c_str());
    }
    t->headers.reset(headers);
    if (headers != nullptr) {
        curl_easy_setopt(e, CURLOPT_HTTPHEADER, headers);
    }
    if (term::verbose()) {
        // Never the token itself: verbose output ends up in CI logs.
        term::status("Requesting", "{} `{}`{}", t->method, request.url,
                     request.token ? " (with an authorization token)" : "");
    }
    return t;
}

Result<Response> finish(Transfer& t, CURLcode code) {
    if (code != CURLE_OK) {
        std::string detail = t.error[0] != '\0' ? std::string{t.error} : curl_easy_strerror(code);
        while (!detail.empty() && (detail.back() == '\n' || detail.back() == '\r' || detail.back() == ' ')) {
            detail.pop_back();
        }
        return fail_kind(ErrorKind::Network, "could not fetch `{}`: {}", t.url, detail);
    }
    curl_easy_getinfo(t.easy.get(), CURLINFO_RESPONSE_CODE, &t.response.status);
    curl_off_t length = -1;
    if (t.method == "HEAD" &&
        curl_easy_getinfo(t.easy.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length) == CURLE_OK && length >= 0) {
        t.response.length = static_cast<std::uint64_t>(length);
    }
    return std::move(t.response);
}

} // namespace

namespace {

bool g_offline = false;

/// Worth trying again: the request never got an answer, or the server is overloaded.
bool spurious(const Result<Response>& result) {
    return !result || result->status >= 500 || result->status == 429;
}

Result<Response> perform_once(const Request& request) {
    return prepare(request).and_then([](std::unique_ptr<Transfer> t) {
        const CURLcode code = curl_easy_perform(t->easy.get());
        return finish(*t, code);
    });
}

/// Retries a request that already failed once (`first`), with a short backoff.
Result<Response> retry(const Request& request, Result<Response> first) {
    auto result = std::move(first);
    const unsigned retries = config::current().retries();
    for (unsigned attempt = 0; attempt < retries && spurious(result); ++attempt) {
        const auto left = retries - attempt;
        term::warn(std::format("{}; retrying ({} {} left)",
                               result ? std::format("`{}` answered HTTP {}", request.url, result->status)
                                      : result.error().message(),
                               left, left == 1 ? "try" : "tries"));
        std::this_thread::sleep_for(std::chrono::milliseconds{250} * (1U << attempt));
        result = perform_once(request);
    }
    return result;
}

} // namespace

void set_offline(bool offline) { g_offline = offline; }

bool offline() { return g_offline || config::current().offline().value_or(false); }

bool is_http_url(std::string_view url) { return url.starts_with("http://") || url.starts_with("https://"); }

std::string origin_of(std::string_view url) {
    if (!is_http_url(url)) {
        return {};
    }
    const auto scheme_end = url.find("://") + 3;
    auto end = url.find_first_of("/?#", scheme_end);
    auto authority = url.substr(scheme_end, end == std::string_view::npos ? url.size() - scheme_end : end - scheme_end);
    if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
        authority.remove_prefix(at + 1); // user info is not part of the origin
    }
    std::string out{url.substr(0, scheme_end)};
    out += authority;
    // The default ports are the same origin as no port.
    if (out.starts_with("http://") && out.ends_with(":80")) {
        out.resize(out.size() - 3);
    } else if (out.starts_with("https://") && out.ends_with(":443")) {
        out.resize(out.size() - 4);
    }
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool same_origin(std::string_view a, std::string_view b) {
    const auto origin = origin_of(a);
    return !origin.empty() && origin == origin_of(b);
}

std::string redact(std::string text, std::string_view secret) {
    if (secret.empty()) {
        return text;
    }
    constexpr std::string_view kRedacted = "<redacted>";
    for (std::size_t pos = 0; (pos = text.find(secret, pos)) != std::string::npos; pos += kRedacted.size()) {
        text.replace(pos, secret.size(), kRedacted);
    }
    return text;
}

Result<Response> get(const Request& request) {
    if (offline()) {
        return fail_kind(ErrorKind::Network, "cannot fetch `{}`: cx is in offline mode", request.url);
    }
    auto result = retry(request, perform_once(request));
    if (!result && request.token) {
        return std::unexpected(Error{redact(result.error().message(), *request.token), result.error().kind()});
    }
    return result;
}

std::vector<Result<Response>> get_all(const std::vector<Request>& requests, std::size_t parallel) {
    std::vector<Result<Response>> results(requests.size(), Result<Response>{fail("request was not run")});
    if (requests.empty()) {
        return results;
    }
    if (requests.size() == 1 || offline()) {
        std::ranges::transform(requests, results.begin(), get);
        return results;
    }
    if (!ensure_global_init()) {
        std::ranges::fill(results, Result<Response>{fail("could not initialize libcurl")});
        return results;
    }
    std::unique_ptr<CURLM, MultiDeleter> multi{curl_multi_init()};
    if (!multi) {
        std::ranges::fill(results, Result<Response>{fail("could not initialize libcurl")});
        return results;
    }

    std::vector<std::unique_ptr<Transfer>> transfers(requests.size());
    std::size_t next = 0;
    std::size_t running = 0;
    const auto start_more = [&] {
        while (next < requests.size() && running < std::max<std::size_t>(parallel, 1)) {
            const std::size_t index = next++;
            auto t = prepare(requests[index]);
            if (!t) {
                results[index] = forward_error(t);
                continue;
            }
            curl_easy_setopt((*t)->easy.get(), CURLOPT_PRIVATE, reinterpret_cast<void*>(index));
            curl_multi_add_handle(multi.get(), (*t)->easy.get());
            transfers[index] = std::move(*t);
            ++running;
        }
    };

    start_more();
    while (running > 0) {
        int still_running = 0;
        if (curl_multi_perform(multi.get(), &still_running) != CURLM_OK) {
            break;
        }
        int queued = 0;
        while (CURLMsg* message = curl_multi_info_read(multi.get(), &queued)) {
            if (message->msg != CURLMSG_DONE) {
                continue;
            }
            void* tag = nullptr;
            curl_easy_getinfo(message->easy_handle, CURLINFO_PRIVATE, &tag);
            const auto index = reinterpret_cast<std::size_t>(tag);
            curl_multi_remove_handle(multi.get(), message->easy_handle);
            results[index] = finish(*transfers[index], message->data.result);
            transfers[index].reset();
            --running;
        }
        start_more();
        if (running > 0) {
            curl_multi_poll(multi.get(), nullptr, 0, 1000, nullptr);
        }
    }
    // Anything still attached failed with the multi handle itself.
    for (std::size_t i = 0; i < transfers.size(); ++i) {
        if (transfers[i]) {
            curl_multi_remove_handle(multi.get(), transfers[i]->easy.get());
            results[i] = fail("could not fetch `{}`: transfer was aborted", requests[i].url);
        }
    }
    // Retried one by one, after the batch, so a slow retry does not hold up the others.
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (spurious(results[i])) {
            results[i] = retry(requests[i], std::move(results[i]));
        }
        if (!results[i] && requests[i].token) {
            results[i] = std::unexpected(
                Error{redact(results[i].error().message(), *requests[i].token), results[i].error().kind()});
        }
    }
    return results;
}

Result<Downloaded> download(const Request& request, const std::filesystem::path& file, const Progress& progress) {
    if (offline()) {
        return fail_kind(ErrorKind::Network, "cannot fetch `{}`: cx is in offline mode", request.url);
    }
    const auto once = [&]() -> Result<Downloaded> {
        std::ofstream out{file, std::ios::binary | std::ios::trunc};
        if (!out) {
            return fail("could not write `{}`", file.string());
        }
        Sha256 hash;
        return prepare(request).and_then([&](std::unique_ptr<Transfer> t) -> Result<Downloaded> {
            t->file = &out;
            t->hash = &hash;
            t->progress = &progress;
            curl_easy_setopt(t->easy.get(), CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(t->easy.get(), CURLOPT_XFERINFOFUNCTION, on_progress);
            curl_easy_setopt(t->easy.get(), CURLOPT_XFERINFODATA, t.get());
            const CURLcode code = curl_easy_perform(t->easy.get());
            if (t->write_failed) {
                return fail("could not write `{}`", file.string());
            }
            const auto received = t->received;
            return finish(*t, code).and_then([&](const Response& response) -> Result<Downloaded> {
                out.close();
                if (!out) {
                    return fail("could not write `{}`", file.string());
                }
                return Downloaded{.status = response.status, .size = received, .sha256 = hash.hex()};
            });
        });
    };
    auto result = once();
    const unsigned retries = config::current().retries();
    for (unsigned attempt = 0; attempt < retries && (!result || result->status >= 500 || result->status == 429);
         ++attempt) {
        const auto left = retries - attempt;
        term::warn(std::format("{}; retrying ({} {} left)",
                               result ? std::format("`{}` answered HTTP {}", request.url, result->status)
                                      : result.error().message(),
                               left, left == 1 ? "try" : "tries"));
        std::this_thread::sleep_for(std::chrono::milliseconds{250} * (1U << attempt));
        result = once();
    }
    if (!result && request.token) {
        return std::unexpected(Error{redact(result.error().message(), *request.token), result.error().kind()});
    }
    return result;
}

} // namespace cx::http
