/**
 * @file server.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The `cx-registry` server: request handling, the connection loop and its commands.
 */
#include "cx/registry/server.hpp"

#include "cx/cli/args.hpp"
#include "cx/cli/command_docs.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/project/cfg.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/checks.hpp"
#include "cx/registry/file_list.hpp"
#include "cx/registry/owners.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/s3_storage.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/net.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <print>
#include <random>
#include <ranges>
#include <set>
#include <system_error>
#include <thread>

namespace cx::registry::server {
namespace {

using std::filesystem::path;

constexpr std::size_t kMaxHead = 64U << 10U;
/// How much larger than the upload limit an uploaded archive may be once decompressed.
constexpr std::size_t kMaxUnpackedRatio = 16;
constexpr int kTimeoutSeconds = 30;
/// How long the signed list of files is valid, in seconds, and how often it is signed again.
constexpr std::int64_t kListValidity = std::int64_t{14} * 24 * 60 * 60;
constexpr std::chrono::hours kListRenewal{24};
/// How many versions `GET /api/v1/checks/pending` lists; a worker asks again when it is through.
constexpr std::size_t kMaxPending = 100;

std::string lower(std::string_view text) {
    std::string out;
    for (char c : text) {
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

std::string_view reason(int status) {
    switch (status) {
    case 100: return "Continue";
    case 200: return "OK";
    case 201: return "Created";
    case 301: return "Moved Permanently";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 429: return "Too Many Requests";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    default: return "Internal Server Error";
    }
}

HttpResponse text(int status, std::string body) {
    if (!body.ends_with('\n')) {
        body += '\n';
    }
    return {.status = status, .headers = {{"Content-Type", "text/plain; charset=utf-8"}}, .body = std::move(body)};
}

std::vector<std::string> split_path(std::string_view target) {
    std::vector<std::string> out;
    for (auto part : target | std::views::split('/')) {
        if (!std::ranges::empty(part)) {
            out.emplace_back(part.begin(), part.end());
        }
    }
    return out;
}

std::uint32_t get_le32(std::string_view data, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + i])) << (8U * i);
    }
    return value;
}

/// Held while files in `.cx-registry/` or the index change, also by `cx-registry owner` and the others.
Result<FileLock> lock_data_dir(const path& root) {
    return FileLock::acquire(root / ".cx-registry" / "lock", "the registry's files");
}

/// A directory for unpacking an upload, removed when it goes out of scope.
class TempDir {
public:
    explicit TempDir(path dir) : dir_(std::move(dir)) {}
    ~TempDir() { (void)fs::remove_all(dir_); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] const path& get() const { return dir_; }

private:
    path dir_;
};

} // namespace

std::optional<std::string> HttpRequest::header(std::string_view name) const {
    auto it = headers.find(lower(name));
    return it == headers.end() ? std::nullopt : std::optional{it->second};
}

Result<HttpRequest> parse_head(std::string_view head) {
    HttpRequest out;
    bool first = true;
    for (auto part : head | std::views::split('\n')) {
        const auto line = trim(std::string_view{part.begin(), part.end()});
        if (first) {
            first = false;
            const auto a = line.find(' ');
            const auto b = a == std::string_view::npos ? a : line.find(' ', a + 1);
            if (b == std::string_view::npos || !line.substr(b + 1).starts_with("HTTP/1.")) {
                return fail("malformed request line `{}`", line);
            }
            out.method = std::string{line.substr(0, a)};
            auto target = line.substr(a + 1, b - a - 1);
            if (const auto q = target.find('?'); q != std::string_view::npos) {
                out.query = std::string{target.substr(q + 1)};
                target = target.substr(0, q);
            }
            out.target = std::string{target};
            continue;
        }
        if (line.empty()) {
            continue;
        }
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            return fail("malformed header line `{}`", line);
        }
        out.headers.insert_or_assign(lower(trim(line.substr(0, colon))), std::string{trim(line.substr(colon + 1))});
    }
    if (out.method.empty()) {
        return fail("empty request");
    }
    return out;
}

std::string serialize(const HttpResponse& response, bool include_body) {
    std::string out = std::format("HTTP/1.1 {} {}\r\n", response.status, reason(response.status));
    for (const auto& [name, value] : response.headers) {
        out += std::format("{}: {}\r\n", name, value);
    }
    out += std::format("Content-Length: {}\r\nConnection: close\r\n\r\n", response.body.size());
    if (include_body) {
        out += response.body;
    }
    return out;
}

Result<std::vector<Token>> parse_tokens(std::string_view text, std::string_view origin) {
    using toml_schema::Kind;
    using toml_schema::TableView;
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<std::vector<Token>> {
        std::vector<Token> out;
        const auto* list = toml::find(doc, "token");
        if (list == nullptr) {
            return out;
        }
        if (!list->is_array()) {
            return fail("in `{}`: `token` must be an array of tables: write `[[token]]`", origin);
        }
        for (const auto& item : list->as_array()) {
            if (!item.is_table()) {
                return fail("in `{}`: `token` must be an array of tables: write `[[token]]`", origin);
            }
            auto view = TableView::validate(item.as_table(), "token",
                                            {{"name", Kind::String},
                                             {"sha256", Kind::String},
                                             {"scopes", Kind::StringArray},
                                             {"packages", Kind::StringArray},
                                             {"user", Kind::String}},
                                            "tokens file", origin);
            if (!view) {
                return forward_error(view);
            }
            Token token{.name = view->string("name").value_or(""),
                        .sha256 = lower(view->string("sha256").value_or("")),
                        .scopes = view->strings("scopes"),
                        .packages = view->strings("packages"),
                        .user = view->string("user")};
            if (token.name.empty() || token.sha256.size() != 64) {
                return fail("in `{}`: every `[[token]]` needs a `name` and the `sha256` of the token", origin);
            }
            for (const auto& scope : token.scopes) {
                if (scope != "publish" && scope != "yank" && scope != "owners" && scope != "check") {
                    return fail("in `{}`: token `{}` has the unknown scope `{}` (expected `publish`, `yank`, "
                                "`owners` or `check`)",
                                origin, token.name, scope);
                }
            }
            out.push_back(std::move(token));
        }
        return out;
    });
}

Result<std::vector<Token>> load_tokens(const path& file) {
    if (!fs::exists(file)) {
        return std::vector<Token>{};
    }
    return fs::read_file(file).and_then([&](const std::string& t) { return parse_tokens(t, file.string()); });
}

std::string format_tokens(const std::vector<Token>& tokens) {
    const auto list = [](const std::vector<std::string>& items) {
        std::string out = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            out += (i == 0 ? "" : ", ") + toml::quote(items[i]);
        }
        return out + "]";
    };
    std::string out = "# cx-registry tokens: only SHA-256 hashes are stored. Manage with `cx-registry token`.\n";
    for (const auto& t : tokens) {
        out += std::format("\n[[token]]\nname = {}\nsha256 = {}\nscopes = {}\n", toml::quote(t.name),
                           toml::quote(t.sha256), list(t.scopes));
        if (!t.packages.empty()) {
            out += std::format("packages = {}\n", list(t.packages));
        }
        if (t.user) {
            out += std::format("user = {}\n", toml::quote(*t.user));
        }
    }
    return out;
}

std::string generate_token() {
    // std::random_device draws from the operating system, as signing::generate() does.
    std::random_device device;
    std::string out = "cxr_";
    for (int i = 0; i < 8; ++i) {
        out += std::format("{:08x}", device());
    }
    return out;
}

// --- Registry -----------------------------------------------------------------

std::optional<std::string> query_param(std::string_view query, std::string_view key) {
    for (auto part : query | std::views::split('&')) {
        const std::string_view item{part.begin(), part.end()};
        const auto eq = item.find('=');
        if (item.substr(0, eq) != key) {
            continue;
        }
        const auto raw = eq == std::string_view::npos ? std::string_view{} : item.substr(eq + 1);
        std::string out;
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '+') {
                out += ' ';
            } else if (unsigned byte = 0;
                       raw[i] == '%' && i + 2 < raw.size() &&
                       std::from_chars(raw.data() + i + 1, raw.data() + i + 3, byte, 16).ptr == raw.data() + i + 3) {
                out += static_cast<char>(byte);
                i += 2;
            } else {
                out += raw[i];
            }
        }
        return out;
    }
    return std::nullopt;
}

namespace {

/// Writes the local config.toml (and its signature) into a storage elsewhere, which clients read it from.
Result<void> copy_config(const path& root, Storage& storage) {
    for (const std::string file : {"config.toml", "config.toml.sig"}) {
        if (!fs::is_regular_file(root / file)) {
            continue;
        }
        auto copied = fs::read_file(root / file).and_then([&](const std::string& text) {
            return storage.read(file).and_then([&](const std::optional<std::string>& there) {
                return there == text ? Result<void>{} : storage.write(file, text);
            });
        });
        if (!copied) {
            return copied;
        }
    }
    return {};
}

} // namespace

Result<Registry> Registry::open(Options options, std::unique_ptr<Storage> storage) {
    if (!fs::is_regular_file(options.root / "config.toml")) {
        return fail("`{}` has no config.toml; create the registry with `cx-registry init {}`",
                    options.root.string(), options.root.string());
    }
    if (options.tokens_file.empty()) {
        options.tokens_file = options.root / ".cx-registry" / "tokens.toml";
    }
    if (!storage) {
        storage = std::make_unique<LocalStorage>(options.root);
    } else if (auto copied = copy_config(options.root, *storage); !copied) {
        return forward_error(copied);
    }
    return Index::open(options.root.string()).and_then([&](Index index) -> Result<Registry> {
        const auto data = options.root / ".cx-registry";
        // Read once; publish and yank keep the search list, the quotas and the pages current.
        auto packages = collect_packages(*storage);
        const auto log_file = data / "log.toml";
        auto events = fs::exists(log_file) ? fs::read_file(log_file).and_then([&](const std::string& text) {
            return owners::parse_log(text, log_file.string());
        })
                                           : Result<std::vector<owners::Event>>{std::vector<owners::Event>{}};
        if (!packages || !events) {
            return std::unexpected(!packages ? packages.error() : events.error());
        }
        auto web = Web::open(data, *packages, index);
        if (!web) {
            return forward_error(web);
        }
        if (options.github) {
            (*web)->link_accounts();
        }
        std::vector<SearchEntry> search;
        for (const auto& package : *packages) {
            if (auto entry = search_entry(package.name, package.versions)) {
                search.push_back(std::move(*entry));
            }
        }
        // Entries from before the log recorded sizes: the archive's.
        const auto size_of = [&](const owners::Event& event) -> std::uint64_t {
            const auto version = Version::parse(event.detail);
            const auto size = version ? storage->size(index.archive_url(event.package, *version))
                                      : Result<std::optional<std::uint64_t>>{std::nullopt};
            return size ? size->value_or(0) : 0;
        };
        auto quota = std::make_unique<Quota>(options.limits, *events, size_of);
        return Registry{std::move(options), std::move(index), std::move(storage),
                        std::move(quota),   std::move(*web),  std::move(search)};
    });
}

std::pair<std::string, std::vector<std::string>> split_api_path(std::span<const std::string> parts) {
    if (parts.empty()) {
        return {};
    }
    // Versions start with a digit and names with a letter, so three parts tell `<name>/<version>/yank`
    // from `<scope>/<name>/<version>`; with two, the second is a version or `owners`.
    const bool scoped = parts.size() >= 3 && is_valid_name(parts[1]);
    const std::size_t used = scoped ? 2 : 1;
    return {scoped ? parts[0] + "/" + parts[1] : parts[0],
            {parts.begin() + static_cast<std::ptrdiff_t>(used), parts.end()}};
}

HttpResponse Registry::handle(const HttpRequest& request) {
    auto response = route(request);
    web_->flush_downloads();
    // Browsers must not take an uploaded file for a page.
    response.headers.emplace_back("X-Content-Type-Options", "nosniff");
    return response;
}

HttpResponse Registry::route(const HttpRequest& request) {
    const auto parts = split_path(request.target);
    // /api/v1/packages/<name>/<rest...>, where the name may be `<scope>/<name>`.
    std::string name;
    std::vector<std::string> rest;
    if (parts.size() >= 5 && parts[0] == "api" && parts[1] == "v1" && parts[2] == "packages") {
        const auto split = split_api_path({parts.begin() + 3, parts.end()});
        name = split.first;
        rest = split.second;
    }
    if (rest.size() == 1 && rest[0] == "owners") {
        if (!is_valid_package_name(name)) {
            return text(400, std::format("invalid package name `{}`", name));
        }
        return owners(request, name);
    }
    if (request.target == "/login" || request.target.starts_with("/login/") || request.target == "/logout" ||
        request.target == "/account" || request.target.starts_with("/account/")) {
        return account(request);
    }
    if (request.target == "/api/v1/checks/pending" && request.method == "GET") {
        return pending_checks(request);
    }
    if (request.target == "/api/v1/trusted-publishing/token") {
        if (request.method != "POST") {
            return {.status = 405, .headers = {{"Allow", "POST"}}, .body = {}};
        }
        return trusted_token(request);
    }
    if (request.method == "GET" || request.method == "HEAD") {
        if (request.target == "/api/v1/search") {
            return search(request);
        }
        return get_file(request); // HEAD: serialize() leaves the body out
    }
    if (request.method != "PUT") {
        return {.status = 405, .headers = {{"Allow", "GET, HEAD, PUT, POST, DELETE"}}, .body = {}};
    }
    if (rest.empty() || rest.size() > 2) {
        return text(404, "not found; the API is PUT /api/v1/packages/<name>/<version>[/yank|/unyank] and "
                         "GET|PUT|DELETE /api/v1/packages/<name>/owners");
    }
    if (!is_valid_package_name(name)) {
        return text(400, std::format("invalid package name `{}`", name));
    }
    auto version = Version::parse(rest[0]);
    if (!version) {
        return text(400, std::format("invalid version `{}`: {}", rest[0], version.error().message()));
    }
    if (rest.size() == 1) {
        return publish(request, name, *version);
    }
    if (rest[1] == "check") {
        return record_check(request, name, *version);
    }
    if (rest[1] != "yank" && rest[1] != "unyank") {
        return text(404, std::format("unknown action `{}` (expected `yank`, `unyank` or `check`)", rest[1]));
    }
    return yank(request, name, *version, rest[1] == "yank");
}

HttpResponse Registry::get_file(const HttpRequest& request) {
    const auto parts = split_path(request.target);
    std::string key;
    for (const auto& part : parts) {
        // Nothing outside the index, and no dot files (the tokens file lives in .cx-registry/).
        if (part.starts_with('.') || part.find('\\') != std::string::npos || part.find('%') != std::string::npos) {
            return web_page(request); // which has no such files of the index, but shows a package's sources
        }
        key += (key.empty() ? "" : "/") + part;
    }
    auto stored = key.empty() ? Result<std::optional<std::string>>{std::nullopt} : storage_->read(key);
    if (!stored) {
        return text(500, stored.error().message());
    }
    if (!*stored) {
        return web_page(request);
    }
    auto& content = *stored;
    const auto etag = std::format("\"{}\"", fs::hex(fs::fnv1a(*content)));
    const bool archive = key.ends_with(".gz");
    HttpResponse response{.status = 200,
                          .headers = {{"ETag", etag},
                                      {"Content-Type", archive ? "application/gzip" : "text/plain; charset=utf-8"}},
                          .body = std::move(*content)};
    if (request.header("if-none-match") == etag) {
        response.status = 304;
        response.body.clear();
    } else if (request.method == "GET") {
        web_->count_download(key);
    }
    return response;
}

HttpResponse Registry::web_page(const HttpRequest& request) {
    auto page = web_->page(request.target, *storage_, index_);
    if (!page) {
        term::warn(page.error().message());
        return text(500, page.error().message());
    }
    if (!*page) {
        return text(404, "not found");
    }
    if ((*page)->location) {
        return {.status = 301, .headers = {{"Location", *(*page)->location}}, .body = {}};
    }
    // Everything on a page is escaped; the policy is a second fence around what publishers wrote.
    return {.status = 200,
            .headers = {{"Content-Type", (*page)->content_type},
                        {"Content-Security-Policy",
                         "default-src 'none'; style-src 'self'; script-src 'unsafe-inline'; base-uri 'none'; "
                         "form-action 'none'; frame-ancestors 'none'"}},
            .body = std::move((*page)->body)};
}

namespace {

/// Whether a token's package pattern covers a package. A pattern without wildcards is one exact name:
/// `fs::glob_match` would read `acme` as a directory, and a token for the package `acme` must not
/// reach the scope `acme/...`.
bool may_touch(const std::string& pattern, const std::string& package) {
    return pattern.find_first_of("*?") == std::string::npos ? pattern == package : fs::glob_match(pattern, package);
}

} // namespace

std::expected<Token, HttpResponse> Registry::authorize(const HttpRequest& request, std::string_view scope,
                                                       const std::string& package) {
    const auto unauthorized = [](std::string message) {
        auto response = text(401, std::move(message));
        response.headers.emplace_back("WWW-Authenticate", "Bearer");
        return std::unexpected(std::move(response));
    };
    const auto header = request.header("authorization");
    if (!header || !header->starts_with("Bearer ") || header->size() <= 7) {
        return unauthorized("this registry needs a token (Authorization: Bearer <token>)");
    }
    const auto hash = sha256_hex(header->substr(7));
    // Read on every request, so `cx-registry token add` takes effect without a restart.
    auto tokens = load_tokens(options_.tokens_file);
    if (!tokens) {
        term::warn(tokens.error().message());
        return std::unexpected(text(500, "the server's tokens file is invalid"));
    }
    auto token = std::ranges::find(*tokens, hash, &Token::sha256);
    if (token == tokens->end()) {
        // A token from trusted publishing, while it lasts.
        const std::scoped_lock guard{locks_->tokens};
        const auto now = time::system_now();
        std::erase_if(issued_, [&](const Issued& i) { return i.expires <= now; });
        const auto issued = std::ranges::find(issued_, hash, &Issued::sha256);
        if (issued == issued_.end()) {
            return unauthorized("the token was not accepted");
        }
        tokens->push_back({.name = std::string{kTrustedTokenPrefix} + issued->identity,
                           .sha256 = hash,
                           .scopes = {"publish"},
                           .packages = issued->packages});
        token = tokens->end() - 1;
    }
    if (scope == "owners" && !token->user) {
        return std::unexpected(text(403, std::format("token `{}` belongs to no user; owners are changed with a user's "
                                                     "token (`cx-registry token add <ROOT> --user <USER> --name "
                                                     "<NAME>`)",
                                                     token->name)));
    }
    // What a check says is the registry's word, not a publisher's.
    if (scope == "check" && token->user) {
        return std::unexpected(text(403, "build results are recorded with an administrator's token, not a user's"));
    }
    const auto action = scope == "owners" ? std::format("change the owners of `{}`", package) : std::string{scope};
    if (!std::ranges::contains(token->scopes, scope)) {
        return std::unexpected(text(403, std::format("token `{}` may not {}", token->name, action)));
    }
    if (!token->packages.empty() &&
        std::ranges::none_of(token->packages, [&](const std::string& p) { return may_touch(p, package); })) {
        return std::unexpected(text(403, std::format("token `{}` may not {} `{}`", token->name, action, package)));
    }
    return *token;
}

namespace {

/** The bytes at a URL (http(s) or file://) or a path. */
Result<std::string> read_location(const std::string& where) {
    if (http::is_http_url(where)) {
        return http::get({.url = where}).and_then([&](const http::Response& response) -> Result<std::string> {
            if (!response.ok()) {
                return fail("`{}` answered HTTP {}", where, response.status);
            }
            return response.body;
        });
    }
    return fs::read_file(file_url_path(where).value_or(path{where}));
}

/** A new random token for trusted publishing. */
std::string random_token() {
    std::random_device device;
    std::string out = "cxtp_";
    for (int i = 0; i < 8; ++i) {
        out += std::format("{:08x}", device());
    }
    return out;
}

} // namespace

Result<std::vector<jwt::Key>> Registry::issuer_keys(const std::string& issuer, const trusted::Settings& settings,
                                                    bool refresh) {
    if (!refresh) {
        const std::scoped_lock guard{locks_->tokens};
        if (const auto cached = jwks_.find(issuer); cached != jwks_.end()) {
            return cached->second;
        }
    }
    // The configured location, else the issuer's OpenID configuration says where its keys are.
    Result<std::string> where = [&]() -> Result<std::string> {
        if (const auto configured = settings.jwks.find(issuer); configured != settings.jwks.end()) {
            return configured->second;
        }
        auto base = issuer;
        while (base.ends_with('/')) {
            base.pop_back();
        }
        return read_location(base + "/.well-known/openid-configuration")
            .and_then([](const std::string& text) { return json::parse(text); })
            .and_then([&](const json::Value& doc) -> Result<std::string> {
                const auto* uri = doc.find("jwks_uri");
                if (uri == nullptr || uri->as_string() == nullptr) {
                    return fail("the OpenID configuration of `{}` has no `jwks_uri`", issuer);
                }
                return *uri->as_string();
            });
    }();
    return where.and_then(read_location)
        .and_then([](const std::string& text) { return jwt::parse_jwks(text); })
        .transform([&](std::vector<jwt::Key> keys) {
            const std::scoped_lock guard{locks_->tokens};
            jwks_.insert_or_assign(issuer, keys);
            return keys;
        })
        .transform_error(context(std::format("could not read the signing keys of `{}`", issuer)));
}

HttpResponse Registry::trusted_token(const HttpRequest& request) {
    if (!jwt::rs256_available()) {
        return text(501, "this cx-registry can't check identity tokens (it is built without mbedTLS, as on Windows)");
    }
    const auto file = data_dir() / "trusted-publishing.toml";
    if (!fs::exists(file)) {
        return text(404, "trusted publishing is not set up on this registry (`cx-registry trust add`)");
    }
    auto settings =
        fs::read_file(file).and_then([&](const std::string& t) { return trusted::parse(t, file.string()); });
    if (!settings) {
        term::warn(settings.error().message());
        return text(500, "the server's trusted-publishing file is invalid");
    }
    auto body = json::parse(request.body);
    const auto* sent = body ? body->find("token") : nullptr;
    if (sent == nullptr || sent->as_string() == nullptr) {
        return text(400, "expected a JSON object with the identity token: {\"token\": \"<JWT>\"}");
    }
    auto token = jwt::parse(*sent->as_string());
    if (!token) {
        return text(400, token.error().message());
    }
    const auto issuer = token->claim("iss").value_or("");
    if (std::ranges::none_of(settings->entries, [&](const trusted::Entry& e) { return e.issuer == issuer; })) {
        return text(403, std::format("no package trusts identities from `{}`", issuer));
    }
    auto keys = issuer_keys(issuer, *settings, false);
    auto verified = keys.and_then([&](const std::vector<jwt::Key>& k) { return jwt::verify(*token, k); });
    if (!verified && keys) {
        // A key the cache doesn't know yet: the issuer may have rotated its keys.
        keys = issuer_keys(issuer, *settings, true);
        verified = keys.and_then([&](const std::vector<jwt::Key>& k) { return jwt::verify(*token, k); });
    }
    if (!keys) {
        return text(502, keys.error().message());
    }
    if (!verified) {
        return text(403, verified.error().message());
    }
    const auto now = time::system_now();
    auto packages = trusted::match(*token, *settings, now);
    if (!packages) {
        return text(403, packages.error().message());
    }
    const auto secret = random_token();
    const auto who = trusted::identity(*token);
    {
        const std::scoped_lock guard{locks_->tokens};
        std::erase_if(issued_, [&](const Issued& i) { return i.expires <= now; });
        issued_.push_back({.sha256 = sha256_hex(secret),
                           .packages = *packages,
                           .expires = now + trusted::kTokenLifetime,
                           .identity = who});
    }
    std::string names;
    for (const auto& package : *packages) {
        names += (names.empty() ? "" : ", ") + package;
    }
    std::println(stderr, "trusted publishing: a token for {} ({})", who, names);
    return {.status = 200,
            .headers = {{"Content-Type", "application/json"}},
            .body = json::Value{json::Object{{"token", secret},
                                             {"expires", time::format_rfc3339(now + trusted::kTokenLifetime)},
                                             {"packages", json::strings(*packages)}}}
                        .dump() +
                    "\n"};
}

std::optional<HttpResponse> Registry::check_owner(const Token& token, const std::string& package, bool exists) {
    if (!token.user) {
        return std::nullopt; // a token without a user: its scopes and package globs decide (as before package owners)
    }
    auto users = owners::load_users(data_dir() / "users.toml");
    auto table = owners::load_owners(data_dir() / "owners.toml");
    auto scopes = owners::load_scopes(data_dir() / "scopes.toml");
    if (!users || !table || !scopes) {
        term::warn(!users ? users.error().message() : !table ? table.error().message() : scopes.error().message());
        return text(500, "the server's users, owners or scopes file is invalid");
    }
    if (!users->has_user(*token.user)) {
        return text(403, std::format("token `{}` belongs to `{}`, who is no longer a user of this registry", token.name,
                                     *token.user));
    }
    if (const std::string scope{package_scope(package)}; !scope.empty()) {
        // The scope's owners own all of it; a package's own owners only what is published already.
        if (owners::owns(*scopes, *users, scope, *token.user) ||
            (exists && owners::owns(*table, *users, package, *token.user))) {
            return std::nullopt;
        }
        if (!scopes->contains(scope) && options_.github) {
            return text(403, std::format("the scope `{}` doesn't exist on this registry; if it is your GitHub name or "
                                         "organization, claim it at {}/account",
                                         scope, options_.public_url));
        }
        if (!scopes->contains(scope)) {
            return text(403, std::format("the scope `{0}` doesn't exist on this registry; an administrator creates it "
                                         "with `cx-registry scope add <ROOT> {0} --owner {1}`",
                                         scope, *token.user));
        }
        return text(403, std::format("`{0}` is not an owner of the scope `{1}`{2}", *token.user, scope,
                                     exists ? std::format(" or of `{}`", package) : std::string{}));
    }
    const auto it = table->find(package);
    if (it == table->end() || it->second.empty()) {
        if (!exists) {
            if (options_.github && options_.github->scoped_only) {
                return text(403, std::format("new packages belong into a scope on this registry, e.g. `{0}/{1}`; claim "
                                             "one at {2}/account",
                                             *token.user, package, options_.public_url));
            }
            return std::nullopt; // a new package: the first publish makes the user its owner
        }
        return text(403, std::format("`{0}` has no owners yet, so only an administrator can give it some: "
                                     "`cx-registry owner add <ROOT> {0} {1}`",
                                     package, *token.user));
    }
    if (!owners::owns(*table, *users, package, *token.user)) {
        return text(403,
                    std::format("`{0}` is not an owner of `{1}`; an owner can add them with `cx owner add {1} {0}`",
                                *token.user, package));
    }
    return std::nullopt;
}

void Registry::log(std::string action, const std::string& package, std::string detail, const Token& token,
                   std::optional<std::uint64_t> size) {
    const owners::Event event{.action = std::move(action),
                              .package = package,
                              .detail = std::move(detail),
                              .user = token.user.value_or(""),
                              .token = token.name,
                              .size = size};
    if (auto logged = owners::log(data_dir() / "log.toml", event); !logged) {
        term::warn(std::format("could not write the audit log: {}", logged.error().message()));
    }
}

Result<Registry::WriteLock> Registry::lock_writes() {
    // Threads wait for each other here, silently; the file lock is for other processes.
    std::unique_lock thread{locks_->writes};
    return lock_data_dir(options_.root).transform([&](FileLock process) {
        return WriteLock{.thread = std::move(thread), .process = std::move(process)};
    });
}

Result<std::vector<IndexVersion>> Registry::versions_of(const std::string& name) const {
    const auto key = index_path(name);
    return storage_->read(key).and_then([&](const std::optional<std::string>& text) {
        return parse_index_file(text.value_or(""), name, key).transform(current_revisions);
    });
}

HttpResponse Registry::owners(const HttpRequest& request, const std::string& name) {
    const bool changes = request.method == "PUT" || request.method == "DELETE";
    std::optional<WriteLock> lock;
    if (changes) {
        auto locked = lock_writes();
        if (!locked) {
            return text(500, locked.error().message());
        }
        lock.emplace(std::move(*locked));
    }
    const auto stored = storage_->size(index_path(name));
    if (!stored) {
        return text(500, stored.error().message());
    }
    const bool exists = stored->has_value();
    auto table = owners::load_owners(data_dir() / "owners.toml");
    if (!table) {
        term::warn(table.error().message());
        return text(500, "the server's owners file is invalid");
    }
    auto scopes = owners::load_scopes(data_dir() / "scopes.toml");
    if (!scopes) {
        term::warn(scopes.error().message());
        return text(500, "the server's scopes file is invalid");
    }
    if (request.method == "GET" || request.method == "HEAD") {
        if (!exists && !table->contains(name)) {
            return text(404, std::format("`{}` is not in this registry", name));
        }
        return {.status = 200,
                .headers = {{"Content-Type", "text/plain; charset=utf-8"}},
                .body = owners::format_owner_list(owners::all_owners(*table, *scopes, name))};
    }
    if (!changes) {
        return {.status = 405, .headers = {{"Allow", "GET, HEAD, PUT, DELETE"}}, .body = {}};
    }
    auto token = authorize(request, "owners", name);
    if (!token) {
        return token.error();
    }
    if (!exists && !table->contains(name)) {
        return text(404, std::format("`{}` is not in this registry", name));
    }
    if (auto denied = check_owner(*token, name, true)) {
        return *denied;
    }
    auto names = owners::parse_owner_list(request.body);
    if (!names) {
        return text(400, names.error().message());
    }
    auto users = owners::load_users(data_dir() / "users.toml");
    if (!users) {
        return text(500, "the server's users file is invalid");
    }
    auto& list = (*table)[name];
    const bool adding = request.method == "PUT";
    for (const auto& owner : *names) {
        if (adding) {
            if (auto ok = owners::check_owner(*users, owner); !ok) {
                return text(400, ok.error().message());
            }
            if (!std::ranges::contains(list, owner)) {
                list.push_back(owner);
            }
        } else {
            if (!std::ranges::contains(list, owner)) {
                const bool through_scope = std::ranges::contains(owners::all_owners(*table, *scopes, name), owner);
                return text(404, through_scope
                                     ? std::format("`{}` owns `{}` through its scope; an administrator changes a "
                                                   "scope's owners with `cx-registry scope`",
                                                   owner, name)
                                     : std::format("`{}` is not an owner of `{}`", owner, name));
            }
            std::erase(list, owner);
        }
    }
    if (owners::all_owners(*table, *scopes, name).empty()) {
        return text(409, std::format("`{}` would have no owners left; add another owner first", name));
    }
    std::ranges::sort(list);
    if (list.empty()) {
        table->erase(name); // a scoped package keeps its scope's owners
    }
    if (auto written = fs::write_file(data_dir() / "owners.toml", owners::format_owners(*table)); !written) {
        return text(500, written.error().message());
    }
    std::string joined;
    for (const auto& owner : *names) {
        joined += (joined.empty() ? "" : ", ") + owner;
    }
    log(adding ? "owner-add" : "owner-remove", name, joined, *token);
    std::println(stderr, "{} owners of {}: {}", adding ? "added to" : "removed from", name, joined);
    return text(200, std::format("{} `{}`: {}", adding ? "added to the owners of" : "removed from the owners of", name,
                                 joined));
}

HttpResponse Registry::search(const HttpRequest& request) const {
    const auto query = query_param(request.query, "q").value_or("");
    std::size_t limit = 20;
    if (const auto given = query_param(request.query, "limit")) {
        unsigned long parsed = 0;
        auto [ptr, ec] = std::from_chars(given->data(), given->data() + given->size(), parsed);
        if (ec != std::errc{} || ptr != given->data() + given->size() || parsed == 0) {
            return text(400, std::format("`limit` must be a positive number, not `{}`", *given));
        }
        limit = std::min<std::size_t>(parsed, 1000);
    }
    const std::shared_lock guard{locks_->search};
    return {.status = 200,
            .headers = {{"Content-Type", "text/plain; charset=utf-8"}},
            .body = serialize_search_file(rank(search_, query, limit))};
}

Result<void> Registry::refresh_search(const std::string& name) {
    return update_search_file(*storage_, name)
        .and_then([&] { return sign(std::string{kSearchFile}); })
        .and_then([&] { return versions_of(name); })
        .transform([&](const std::vector<IndexVersion>& versions) {
            const std::scoped_lock guard{locks_->search};
            std::erase_if(search_, [&](const SearchEntry& e) { return e.name == name; });
            if (auto entry = search_entry(name, versions)) {
                search_.push_back(std::move(*entry));
            }
        });
}

Result<void> Registry::sign(const std::string& key) {
    if (!options_.signing_key) {
        return {};
    }
    return storage_->read(key).and_then([&](const std::optional<std::string>& content) {
        return storage_->write(key + ".sig", signing::sign(content.value_or(""), *options_.signing_key)).and_then([&] {
            return update_file_list(*storage_, {key}, *options_.signing_key, time::system_now());
        });
    });
}

Result<void> Registry::renew_file_list(std::int64_t now) {
    if (!options_.signing_key) {
        return {};
    }
    auto lock = lock_writes();
    if (!lock) {
        return forward_error(lock);
    }
    const auto& key = *options_.signing_key;
    // Only what this server signed: listing a file someone else put there would vouch for it.
    const auto is_ours = [&](const std::string& name) -> Result<bool> {
        const auto text = storage_->read(name);
        const auto signature = storage_->read(name + ".sig");
        if (!text || !signature) {
            return std::unexpected(!text ? text.error() : signature.error());
        }
        return *text && *signature &&
               signing::verify(**text, **signature, {signing::public_key(key)}, name).has_value();
    };
    if (const auto list = load_file_list(*storage_, key); list && *list) {
        // Every change since has updated it, but for config.toml, which is edited by hand.
        return is_ours("config.toml").and_then([&](bool ours) {
            return replace_file_list(*storage_, **list,
                                     ours ? std::vector<std::string>{"config.toml"} : std::vector<std::string>{}, key,
                                     now, kListValidity);
        });
    }
    auto stored = storage_->list();
    if (!stored) {
        return forward_error(stored);
    }
    std::vector<std::string> ours;
    for (const auto& file : *stored) {
        constexpr std::string_view kSignature = ".sig";
        if (!file.ends_with(kSignature)) {
            continue;
        }
        auto name = file.substr(0, file.size() - kSignature.size());
        auto mine = name == kFileList ? Result<bool>{false} : is_ours(name);
        if (!mine) {
            return forward_error(mine);
        }
        if (*mine) {
            ours.push_back(std::move(name));
        }
    }
    return write_file_list(*storage_, ours, key, now, kListValidity);
}

HttpResponse Registry::publish(const HttpRequest& request, const std::string& name, const Version& version) {
    auto token = authorize(request, "publish", name);
    if (!token) {
        return token.error();
    }
    const auto index_file = index_path(name);
    // Asked again when the lock is held: another upload may have come first.
    const auto refuse = [&]() -> std::optional<HttpResponse> {
        const auto stored = storage_->size(index_file);
        return stored ? check_owner(*token, name, stored->has_value()) : text(500, stored.error().message());
    };
    if (auto denied = refuse()) {
        return *denied;
    }
    const auto publisher = Quota::publisher(token->user.value_or(""), token->name);
    if (publisher) {
        if (const auto wait = quota_->try_upload(*publisher, time::system_now())) {
            auto refused = text(429, std::format("`{}` may send {} uploads per hour; try again in {} min", *publisher,
                                                 options_.limits.uploads_per_hour, (*wait + 59) / 60));
            refused.headers.emplace_back("Retry-After", std::to_string(*wait));
            return refused;
        }
    }
    // The body: u32 LE length, the index entry, u32 LE length, the archive, then for each prebuilt
    // binary its path and its bytes, each also after a u32 LE length.
    const std::string_view body = request.body;
    if (body.size() < 8) {
        return text(400, "malformed upload: expected the index entry and the archive");
    }
    std::vector<std::string_view> parts;
    for (std::size_t at = 0; at < body.size();) {
        if (body.size() - at < 4 || get_le32(body, at) > body.size() - at - 4) {
            return text(400, "malformed upload: the lengths don't match the body");
        }
        const std::size_t size = get_le32(body, at);
        parts.push_back(body.substr(at + 4, size));
        at += 4 + size;
    }
    if (parts.size() < 2 || parts.size() % 2 != 0) {
        return text(400, "malformed upload: expected the index entry, the archive and pairs of binary paths and bytes");
    }
    const auto entry_text = parts[0];
    const auto archive = parts[1];
    std::map<std::string, std::string_view> binaries; // path -> bytes
    for (std::size_t i = 2; i + 1 < parts.size(); i += 2) {
        binaries.emplace(std::string{parts[i]}, parts[i + 1]);
    }

    auto uploaded = parse_index_file(entry_text, name, "the uploaded index entry");
    if (!uploaded || uploaded->size() != 1) {
        return text(400, uploaded ? "the upload must contain exactly one [[version]]" : uploaded.error().message());
    }
    auto entry = uploaded->front();
    if (entry.version != version) {
        return text(400, std::format("the index entry is for version {}, but the URL says {}", entry.version, version));
    }
    const auto checksum = "sha256:" + sha256_hex(archive);
    if (entry.checksum != checksum) {
        return text(400, std::format("checksum mismatch: the entry says {}, the archive is {}", entry.checksum,
                                     checksum));
    }

    // Why the version can't be added to what is stored now.
    const auto conflict = [&]() -> std::optional<HttpResponse> {
        const auto existing = versions_of(name);
        if (!existing) {
            return text(500, existing.error().message());
        }
        if (std::ranges::contains(*existing, version, &IndexVersion::version)) {
            return text(409, std::format("{} {} is already published; a version can't be replaced (publish a new "
                                         "version)",
                                         name, version));
        }
        return std::nullopt;
    };
    if (auto refused = conflict()) {
        return *refused;
    }

    // Unpack the archive and check that its cx.toml says what the entry says.
    const auto prefix = std::format("{}-{}", package_file_name(name), version);
    static std::atomic<unsigned> uploads{0}; // the same archive may be uploaded twice at the same time
    const TempDir tmp{data_dir() / "tmp" / std::format("{}-{}", prefix, ++uploads)};
    if (auto cleared =
            fs::remove_all(tmp.get()).and_then([&](std::uintmax_t) { return fs::create_directories(tmp.get()); });
        !cleared) {
        return text(500, cleared.error().message());
    }
    // An upload is untrusted: a small archive mustn't unpack into gigabytes.
    const auto unpacked = archive::extract_tar_gz(
        archive, tmp.get(), {.limits = {.max_size = kMaxUnpackedRatio * options_.max_upload, .configurable = false}});
    if (!unpacked) {
        return text(400, std::format("the archive could not be unpacked: {}", unpacked.error().message()));
    }
    if (!fs::is_regular_file(tmp.get() / prefix / kManifestName)) {
        return text(400, std::format("the archive must be a .tar.gz with `{}/cx.toml`", prefix));
    }
    auto manifest = load_manifest(tmp.get() / prefix);
    if (!manifest) {
        return text(400, manifest.error().message());
    }
    if (manifest->name != name || manifest->version != version.to_string()) {
        return text(400, std::format("the archive's cx.toml is {} {}, but the URL says {} {}", manifest->name,
                                     manifest->version, name, version));
    }
    const auto& url = index_.url();
    auto expected = make_index_entry(*manifest, checksum, url, [&](const std::optional<std::string>&) {
        return Result<std::string>{url};
    });
    if (!expected) {
        return text(400, expected.error().message());
    }
    entry.yanked = false;
    // The registry records when it accepted the upload; a date the client sent is not trusted.
    entry.published = std::nullopt;
    // Prebuilt binaries: each one listed is uploaded here, stored by the registry and matches its checksum.
    for (const auto& binary : entry.binaries) {
        if (auto checked = check_binary_url(binary, name, version.to_string()); !checked) {
            return text(400, checked.error().message());
        }
        const auto uploaded_binary = binaries.find(binary.url);
        if (uploaded_binary == binaries.end()) {
            return text(400, std::format("the binary `{}` is listed but wasn't uploaded", binary.url));
        }
        if ("sha256:" + sha256_hex(uploaded_binary->second) != binary.checksum) {
            return text(400, std::format("checksum mismatch for the binary `{}`", binary.url));
        }
    }
    if (binaries.size() != entry.binaries.size()) {
        return text(400, "the upload has binaries the index entry doesn't list");
    }
    expected->binaries = entry.binaries;
    // Clients from before this key don't send it; the archive's cx.toml says it.
    if (!entry.freestanding) {
        entry.freestanding = expected->freestanding;
    }
    if (serialize_index_version(*expected) != serialize_index_version(entry)) {
        return text(400, "the index entry doesn't match the package's cx.toml (its dependencies, features or "
                         "build scripts differ); publish with `cx publish`");
    }

    expected->published = time::system_now();
    PackageArchive package{.path = prefix + ".tar.gz", .bytes = std::string{archive}, .checksum = checksum, .files = 0};
    for (const auto& [path, bytes] : binaries) {
        package.binaries.push_back({.path = path, .bytes = std::string{bytes}});
    }
    std::uint64_t size = archive.size();
    for (const auto& [path, bytes] : binaries) {
        size += bytes.size();
    }

    // From here on one at a time. Another upload may have come first: look again.
    const auto lock = lock_writes();
    if (!lock) {
        return text(500, lock.error().message());
    }
    if (auto denied = refuse()) {
        return *denied;
    }
    if (auto refused = conflict()) {
        return *refused;
    }
    if (publisher) {
        if (const auto fits = quota_->check_storage(*publisher, size); !fits) {
            return text(403, fits.error().message());
        }
    }
    auto published = publish_static(index_, *storage_, name, package, *expected)
                         .and_then([&] { return sign(index_file); })
                         .and_then([&] { return refresh_search(name); });
    if (!published) {
        return text(500, published.error().message());
    }
    if (publisher) {
        quota_->add_storage(*publisher, size);
    }
    const auto all = versions_of(name);
    const auto newest = all ? search_entry(name, *all) : std::nullopt;
    if (newest && newest->version == version.to_string()) {
        web_->set_readme(name, find_readme(tmp.get() / prefix));
    }
    web_->add_version(name, *expected, index_);
    web_->changed();
    // The first publish by a user makes them the package's only owner; a scoped one has its scope's.
    if (token->user && package_scope(name).empty()) {
        auto table = owners::load_owners(data_dir() / "owners.toml");
        if (table && !table->contains(name)) {
            table->emplace(name, std::vector<std::string>{*token->user});
            table = fs::write_file(data_dir() / "owners.toml", owners::format_owners(*table)).transform([&] {
                return std::move(*table);
            });
        }
        if (!table) {
            term::warn(std::format("could not record the owner of `{}`: {}", name, table.error().message()));
        }
    }
    log("publish", name, version.to_string(), *token, size);
    std::println(stderr, "published {} {}", name, version);
    return text(201, std::format("published {} {}", name, version));
}

HttpResponse Registry::yank(const HttpRequest& request, const std::string& name, const Version& version,
                            bool yanked) {
    auto token = authorize(request, "yank", name);
    if (!token) {
        return token.error();
    }
    const auto lock = lock_writes();
    if (!lock) {
        return text(500, lock.error().message());
    }
    const auto file = index_path(name);
    const auto stored = storage_->read(file);
    if (!stored) {
        return text(500, stored.error().message());
    }
    if (!*stored) {
        return text(404, std::format("`{}` is not in this registry", name));
    }
    if (auto denied = check_owner(*token, name, true)) {
        return *denied;
    }
    auto updated = set_yanked(**stored, version, yanked);
    if (!updated) {
        return text(404, updated.error().message());
    }
    auto written = storage_->write(file, *updated).and_then([&] { return sign(file); }).and_then([&] {
        return refresh_search(name);
    });
    if (!written) {
        return text(500, written.error().message());
    }
    web_->changed();
    log(yanked ? "yank" : "unyank", name, version.to_string(), *token);
    std::println(stderr, "{} {} {}", yanked ? "yanked" : "un-yanked", name, version);
    return text(200, std::format("{} {} {}", yanked ? "yanked" : "un-yanked", name, version));
}

namespace {

/// The platform a check's name means: `linux-x86_64` (a host) or a `--target` triple.
cfg::Platform check_platform(std::string_view name) {
    const auto dash = name.find('-');
    const auto os = name.substr(0, dash);
    if (dash != std::string_view::npos && (os == "linux" || os == "macos" || os == "windows")) {
        const auto rest = os == "linux" ? "unknown-linux-gnu" : os == "macos" ? "apple-darwin" : "pc-windows-msvc";
        return cfg::from_triple(std::format("{}-{}", name.substr(dash + 1), rest));
    }
    return cfg::from_triple(name);
}

bool is_platform_name(std::string_view name) {
    return !name.empty() && name.size() <= 64 && std::ranges::all_of(name, [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.';
    });
}

} // namespace

HttpResponse Registry::pending_checks(const HttpRequest& request) {
    // `*`: only a token for every package may see the whole queue.
    if (auto token = authorize(request, "check", "*"); !token) {
        return token.error();
    }
    const auto platform = query_param(request.query, "platform").value_or("");
    if (!is_platform_name(platform)) {
        return text(400, "`platform` must name one, e.g. `linux-x86_64`");
    }
    auto packages = collect_packages(*storage_);
    auto checks = load_checks(*storage_);
    if (!packages || !checks) {
        return text(500, !packages ? packages.error().message() : checks.error().message());
    }
    std::set<std::pair<std::string, std::string>> done;
    for (const auto& check : *checks) {
        if (check.platform == platform) {
            done.emplace(check.name, check.version);
        }
    }
    struct Pending {
        std::int64_t published = 0;
        std::string name;
        std::string version;
        auto operator<=>(const Pending&) const = default;
    };
    std::vector<Pending> pending;
    const auto target = check_platform(platform);
    for (const auto& package : *packages) {
        for (const auto& version : package.versions) {
            auto number = version.version.to_string();
            if (!version.yanked && builds_on(version, target) && !done.contains({package.name, number})) {
                pending.push_back({version.published.value_or(0), package.name, std::move(number)});
            }
        }
    }
    std::ranges::sort(pending);
    std::string body;
    for (const auto& item : pending | std::views::take(kMaxPending)) {
        body +=
            std::format("[[version]]\nname = {}\nversion = {}\n", toml::quote(item.name), toml::quote(item.version));
    }
    return {.status = 200, .headers = {{"Content-Type", "text/plain; charset=utf-8"}}, .body = std::move(body)};
}

HttpResponse Registry::record_check(const HttpRequest& request, const std::string& name, const Version& version) {
    auto token = authorize(request, "check", name);
    if (!token) {
        return token.error();
    }
    const auto body = toml::parse(request.body, "the request");
    const auto* platform = body ? toml::find(*body, "platform") : nullptr;
    const auto* ok = body ? toml::find(*body, "ok") : nullptr;
    if (platform == nullptr || !platform->is_string() || !is_platform_name(platform->as_string()) || ok == nullptr ||
        !ok->is_bool()) {
        return text(400, "expected `platform = \"linux-x86_64\"` and `ok = true` or `false`");
    }
    const auto lock = lock_writes();
    if (!lock) {
        return text(500, lock.error().message());
    }
    const auto versions = versions_of(name);
    if (!versions) {
        return text(500, versions.error().message());
    }
    if (!std::ranges::contains(*versions, version, &IndexVersion::version)) {
        return text(404, std::format("`{}` {} is not in this registry", name, version));
    }
    auto recorded = registry::record_check(*storage_, {.name = name,
                                                       .version = version.to_string(),
                                                       .platform = platform->as_string(),
                                                       .ok = ok->as_bool(),
                                                       .checked = time::system_now()})
                        .and_then([&] { return sign(std::string{kChecksFile}); });
    if (!recorded) {
        return text(500, recorded.error().message());
    }
    web_->changed();
    return text(200, std::format("recorded that {} {} {} on {}", name, version, ok->as_bool() ? "builds" : "fails",
                                 platform->as_string()));
}

// --- the connection loop ------------------------------------------------------

namespace {

/// Reads one request, answers it and closes the connection.
void handle_connection(Registry& registry, const net::Socket& socket) {
    // A client that sends its headers a byte at a time mustn't keep a thread busy.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{kTimeoutSeconds};
    std::string data;
    std::array<char, 16384> buffer{};
    std::size_t head_end = std::string::npos;
    const auto reply = [&](const HttpResponse& response, bool include_body = true) {
        (void)net::write_all(socket, serialize(response, include_body));
    };
    while (head_end == std::string::npos) {
        auto n = net::read(socket, buffer.data(), buffer.size());
        if (!n || *n == 0) {
            return;
        }
        data.append(buffer.data(), *n);
        head_end = data.find("\r\n\r\n");
        if (head_end == std::string::npos && std::chrono::steady_clock::now() > deadline) {
            return;
        }
        if (head_end == std::string::npos && data.size() > kMaxHead) {
            reply(text(413, "the request headers are too large"));
            return;
        }
    }
    auto request = parse_head(std::string_view{data}.substr(0, head_end));
    if (!request) {
        reply(text(400, request.error().message()));
        return;
    }
    std::size_t length = 0;
    if (const auto value = request->header("content-length")) {
        auto [ptr, ec] = std::from_chars(value->data(), value->data() + value->size(), length);
        if (ec != std::errc{} || ptr != value->data() + value->size()) {
            reply(text(400, "invalid Content-Length"));
            return;
        }
    } else if (request->header("transfer-encoding")) {
        reply(text(400, "chunked uploads are not supported; send a Content-Length"));
        return;
    }
    if (length > registry.max_upload()) {
        reply(text(413, std::format("the upload is larger than the server's limit of {} bytes", registry.max_upload())));
        return;
    }
    if (length > 0 && request->header("expect").transform(lower) == "100-continue") {
        (void)net::write_all(socket, "HTTP/1.1 100 Continue\r\n\r\n");
    }
    request->body = data.substr(head_end + 4);
    while (request->body.size() < length) {
        auto n = net::read(socket, buffer.data(), buffer.size());
        if (!n || *n == 0) {
            return;
        }
        request->body.append(buffer.data(), *n);
    }
    request->body.resize(length);

    const auto response = registry.handle(*request);
    std::println(stderr, "{} {} {}", request->method, request->target, response.status);
    reply(response, request->method != "HEAD");
}

Result<std::pair<std::string, std::uint16_t>> parse_listen(std::string_view text) {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos) {
        return fail("`--listen` must be HOST:PORT, e.g. 127.0.0.1:8080");
    }
    auto host = std::string{text.substr(0, colon)};
    if (host.starts_with('[') && host.ends_with(']')) {
        host = host.substr(1, host.size() - 2); // [::1]:8080
    }
    const auto port_text = text.substr(colon + 1);
    unsigned port = 0;
    auto [ptr, ec] = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (ec != std::errc{} || ptr != port_text.data() + port_text.size() || port > 65535) {
        return fail("invalid port `{}` in `--listen`", port_text);
    }
    return std::pair{host.empty() ? std::string{"0.0.0.0"} : host, static_cast<std::uint16_t>(port)};
}

Result<signing::SecretKey> read_key(const std::string& file) {
    return fs::read_file(file)
        .and_then([](const std::string& t) { return signing::parse_secret_key(t); })
        .transform_error(context(std::format("could not read the signing key `{}`", file)));
}

path tokens_path(const args::Matches& m, const path& root) {
    const auto explicit_file = m.value("tokens");
    return explicit_file ? path{*explicit_file} : root / ".cx-registry" / "tokens.toml";
}

const args::Option kTokens{"tokens", 0, "FILE", "The tokens file (default: <ROOT>/.cx-registry/tokens.toml)"};
const args::Option kKey{"signing-key", 0, "FILE", "Sign index files with this key (from `cx index keygen`)"};

std::vector<args::Command> commands() {
    return {
        {"init",
         "Create a registry in a directory: its config.toml, with `dl` and `api`",
         {{"ROOT", "The index directory", true}},
         {{"url", 0, "URL",
           "The address clients use, e.g. https://cx.example.com (default: `api` relative to the index)"},
          kKey},
         std::nullopt},
        {"serve",
         "Serve the registry and its publish API",
         {{"ROOT", "The index directory", true}},
         {{"listen", 0, "HOST:PORT", "Where to listen (default: 127.0.0.1:8080; port 0 picks a free one)"},
          kTokens,
          kKey,
          {"max-upload", 0, "MIB", "The largest accepted upload, in MiB (default: 64)"},
          {"quota", 0, "MIB", "What a user's packages may take together, in MiB (default: no limit)"},
          {"max-uploads-per-hour", 0, "N", "How often a user may upload within an hour (default: no limit)"},
          {"storage", 0, "URL", "Keep the index and archives in an object store: s3://<BUCKET>[/<PREFIX>]"},
          {"s3-endpoint", 0, "URL", "The object store's address (default: Amazon's for AWS_REGION)"},
          {"threads", 0, "N", "How many requests are handled at the same time (default: 8)"}},
         std::nullopt},
        {"token",
         "Manage publish tokens: `token add|list|remove`",
         {{"ACTION", "add, list or remove", true},
          {"ROOT", "The index directory", true},
          {"NAME", "The token's name (remove)", false}},
         {{"name", 0, "NAME", "The new token's name (add)"},
          {"scope", 0, "SCOPE",
           "publish, yank, owners or check (repeatable; default: the first three with --user, else the first two)",
           true},
          {"package", 0, "GLOB", "Only for these packages (repeatable; default: all)", true},
          {"user", 0, "USER", "The token's user, who may then only publish packages they own (add)"},
          kTokens},
         std::nullopt},
        {"user",
         "Manage users, who own packages: `user add|list|remove|link`",
         {{"ACTION", "add, list, remove or link", true},
          {"ROOT", "The index directory", true},
          {"NAME", "The user (add, remove, link)", false}},
         {{"github-id", 0, "N", "The number of the user's GitHub account (link)"}, kTokens},
         std::nullopt},
        {"team",
         "Manage teams of users, which can own packages as `team:<name>`: `team add|list|remove`",
         {{"ACTION", "add, list or remove", true},
          {"ROOT", "The index directory", true},
          {"NAME", "The team (add, remove)", false}},
         {{"member", 0, "USER", "A member (add; repeatable, added to an existing team's)", true}},
         std::nullopt},
        {"scope",
         "Manage scopes, whose owners publish `<scope>/<name>` packages: `scope add|list|remove`",
         {{"ACTION", "add, list or remove", true},
          {"ROOT", "The index directory", true},
          {"SCOPE", "The scope (add, remove)", false}},
         {{"owner", 0, "OWNER",
           "A user, or `team:<name>` (repeatable; add: to a new or existing scope; remove: only this owner)", true}},
         std::nullopt},
        {"trust",
         "Say which CI identities may publish a package without a token: `trust add|list|remove`",
         {{"ACTION", "add, list or remove", true},
          {"ROOT", "The index directory", true},
          {"PACKAGE", "The package (add, remove; list: only this one)", false}},
         {{"github", 0, "OWNER/REPO", "The GitHub repository whose workflow may publish (add; remove: only its entry)"},
          {"workflow", 0, "FILE", "The workflow file in .github/workflows/, e.g. release.yml (add)"},
          {"environment", 0, "NAME", "The deployment environment the job must use (add)"},
          {"audience", 0, "HOST", "The audience identity tokens must name: the host of the registry's `api` (add)"},
          {"issuer", 0, "URL", "The OIDC issuer (default: GitHub Actions')"},
          {"jwks", 0, "URL|FILE", "Read the issuer's keys from here instead of its OpenID configuration"}},
         std::nullopt},
        {"owner",
         "Show or change any package's owners, as the administrator: `owner list|add|remove`",
         {{"ACTION", "list, add or remove", true},
          {"ROOT", "The index directory", true},
          {"PACKAGE", "The package", true},
          {"OWNER", "A user, or `team:<name>` (add, remove)", false}},
         {},
         std::nullopt},
    };
}

std::string usage() {
    std::string out = std::format("cx-registry {}: a small registry server for cx\n\nUsage: cx-registry <COMMAND> "
                                  "[OPTIONS]\n\nCommands:\n",
                                  kVersion);
    for (const auto& c : commands()) {
        out += std::format("  {:<8}{}\n", c.name, c.summary);
    }
    out += "\nRun `cx-registry <COMMAND> --help` for details.\n";
    return out;
}

Result<int> cmd_init(const args::Matches& m) {
    const path root{*m.positional(0)};
    // Without --url, `api` is relative to wherever clients find the index.
    std::string api = "api";
    if (const auto url = m.value("url")) {
        if (!http::is_http_url(*url)) {
            return fail("`--url` must be the http:// or https:// address clients use, not `{}`", *url);
        }
        api = *url;
        while (api.ends_with('/')) {
            api.pop_back();
        }
        api += "/api";
    }
    const auto config = root / "config.toml";
    if (fs::exists(config)) {
        return fail("`{}` already exists; edit it by hand", config.string());
    }
    const auto text = std::format("dl = \"archives/{{name}}-{{version}}.tar.gz\"\napi = {}\n", toml::quote(api));
    return fs::write_file(config, text)
        .and_then([&]() -> Result<void> {
            const auto key = m.value("signing-key");
            if (!key) {
                return {};
            }
            return read_key(*key).and_then([&](const signing::SecretKey& secret) {
                return fs::write_file(config.string() + ".sig", signing::sign(text, secret));
            });
        })
        .transform([&] {
            term::status("Created", "registry in `{}`; serve it with `cx-registry serve {}`", root.string(),
                         root.string());
            return 0;
        });
}

std::string variable(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? value : "";
}

/// `--storage s3://...`: the bucket, with the usual AWS variables. Null without the option.
Result<std::unique_ptr<Storage>> open_storage(const args::Matches& m) {
    const auto where = m.value("storage");
    if (!where) {
        if (m.value("s3-endpoint")) {
            return fail_kind(ErrorKind::Usage, "`--s3-endpoint` needs `--storage s3://<BUCKET>`");
        }
        return nullptr;
    }
    S3Options s3;
    if (auto parsed = parse_s3_url(*where, s3); !parsed) {
        return forward_error(parsed);
    }
    s3.credentials = {.region = variable("AWS_REGION"),
                      .access_key = variable("AWS_ACCESS_KEY_ID"),
                      .secret_key = variable("AWS_SECRET_ACCESS_KEY")};
    if (s3.credentials.access_key.empty() || s3.credentials.secret_key.empty()) {
        return fail("`--storage {}` needs the bucket's credentials in AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY",
                    *where);
    }
    s3.endpoint = m.value("s3-endpoint").value_or("");
    while (s3.endpoint.ends_with('/')) {
        s3.endpoint.pop_back();
    }
    if (s3.credentials.region.empty()) {
        if (s3.endpoint.empty()) {
            return fail("`--storage {}` needs the bucket's region in AWS_REGION (or `--s3-endpoint` for a store that "
                        "isn't Amazon's)",
                        *where);
        }
        s3.credentials.region = "us-east-1"; // what other stores take when they have no regions
    }
    if (s3.endpoint.empty()) {
        s3.endpoint = std::format("https://s3.{}.amazonaws.com", s3.credentials.region);
    }
    if (!http::is_http_url(s3.endpoint)) {
        return fail("`--s3-endpoint` must be an https:// address, not `{}`", s3.endpoint);
    }
    return std::make_unique<S3Storage>(std::move(s3));
}

/// Accounts through GitHub, when `.cx-registry/github.toml` exists.
Result<void> open_accounts(const path& root, Options& options) {
    const auto file = root / ".cx-registry" / "github.toml";
    if (!fs::exists(file)) {
        return {};
    }
    return fs::read_file(file)
        .and_then([&](const std::string& text) { return accounts::parse_settings(text, file.string()); })
        .and_then([&](accounts::Settings settings) {
            settings.client_secret = variable("CX_GITHUB_CLIENT_SECRET");
            return Index::open(root.string()).and_then([&](const Index& index) -> Result<void> {
                options.public_url = public_address(index);
                if (options.public_url.empty()) {
                    return fail("signing in with GitHub needs the registry's address: set `api = "
                                "\"https://<HOST>/api\"` in `{}`",
                                (root / "config.toml").string());
                }
                if (settings.client_secret.empty()) {
                    return fail("`{}` turns on signing in with GitHub, which needs the OAuth app's client secret in "
                                "CX_GITHUB_CLIENT_SECRET",
                                file.string());
                }
                options.github = std::move(settings);
                return {};
            });
        });
}

Result<int> cmd_serve(const args::Matches& m) {
    const path root{*m.positional(0)};
    auto listen_at = parse_listen(m.value("listen").value_or("127.0.0.1:8080"));
    if (!listen_at) {
        return forward_error(listen_at);
    }
    Options options{.root = root, .tokens_file = tokens_path(m, root), .signing_key = std::nullopt};
    if (const auto key = m.value("signing-key")) {
        auto secret = read_key(*key);
        if (!secret) {
            return forward_error(secret);
        }
        options.signing_key = *secret;
    }
    if (const auto mib = m.value("max-upload")) {
        std::size_t value = 0;
        auto [ptr, ec] = std::from_chars(mib->data(), mib->data() + mib->size(), value);
        if (ec != std::errc{} || ptr != mib->data() + mib->size() || value == 0 || value > 4096) {
            return fail("`--max-upload` must be a number of MiB from 1 to 4096");
        }
        options.max_upload = value << 20U;
    }
    const auto number = [&](std::string_view option, std::uint64_t max) -> Result<std::optional<std::uint64_t>> {
        const auto given = m.value(option);
        if (!given) {
            return std::optional<std::uint64_t>{};
        }
        std::uint64_t value = 0;
        auto [ptr, ec] = std::from_chars(given->data(), given->data() + given->size(), value);
        if (ec != std::errc{} || ptr != given->data() + given->size() || value == 0 || value > max) {
            return fail("`--{}` must be a number from 1 to {}", option, max);
        }
        return std::optional{value};
    };
    auto quota = number("quota", std::uint64_t{1} << 30U);
    auto uploads = number("max-uploads-per-hour", 1'000'000);
    auto threads = number("threads", 256);
    for (const auto& given : {std::ref(quota), std::ref(uploads), std::ref(threads)}) {
        if (!given.get()) {
            return forward_error(given.get());
        }
    }
    auto storage = open_storage(m);
    if (!storage) {
        return forward_error(storage);
    }
    if (auto set = open_accounts(root, options); !set) {
        return forward_error(set);
    }
    options.limits = {.storage = quota->value_or(0) << 20U, .uploads_per_hour = uploads->value_or(0)};
    return Registry::open(std::move(options), std::move(*storage)).and_then([&](Registry registry) -> Result<int> {
        if (auto renewed = registry.renew_file_list(time::system_now()); !renewed) {
            return forward_error(renewed);
        }
        return serve(registry, listen_at->first, listen_at->second, static_cast<unsigned>(threads->value_or(8)))
            .transform([] { return 0; });
    });
}

Result<int> cmd_token(const args::Matches& m) {
    const auto action = *m.positional(0);
    const path root{*m.positional(1)};
    const auto file = tokens_path(m, root);
    auto tokens = load_tokens(file);
    if (!tokens) {
        return forward_error(tokens);
    }
    if (action == "list") {
        for (const auto& t : *tokens) {
            std::string scopes;
            for (const auto& s : t.scopes) {
                scopes += (scopes.empty() ? "" : ",") + s;
            }
            std::string packages;
            for (const auto& p : t.packages) {
                packages += (packages.empty() ? "" : ",") + p;
            }
            std::println("{}  scopes={}  packages={}{}", t.name, scopes, packages.empty() ? "*" : packages,
                         t.user ? "  user=" + *t.user : "");
        }
        return 0;
    }
    if (action == "remove") {
        const auto name = m.positional(2);
        if (!name) {
            return fail("usage: `cx-registry token remove <ROOT> <NAME>`");
        }
        const auto before = tokens->size();
        std::erase_if(*tokens, [&](const Token& t) { return t.name == *name; });
        if (tokens->size() == before) {
            return fail("there is no token named `{}` in `{}`", *name, file.string());
        }
        return config::write_private_file(file, format_tokens(*tokens)).transform([&] {
            term::status("Removed", "token `{}`", *name);
            return 0;
        });
    }
    if (action != "add") {
        return fail("unknown `cx-registry token` action `{}` (expected `add`, `list` or `remove`)", action);
    }
    const auto name = m.value("name");
    if (!name || !is_valid_name(*name)) {
        return fail("`cx-registry token add` needs `--name <NAME>` (letters, digits, `-` and `_`)");
    }
    if (std::ranges::contains(*tokens, *name, &Token::name)) {
        return fail("a token named `{}` already exists; remove it first with `cx-registry token remove {} {}`", *name,
                    root.string(), *name);
    }
    const auto user = m.value("user");
    if (user) {
        auto users = owners::load_users(root / ".cx-registry" / "users.toml");
        if (!users) {
            return forward_error(users);
        }
        if (!users->has_user(*user)) {
            return fail("there is no user `{0}`; create it with `cx-registry user add {1} {0}`", *user, root.string());
        }
    }
    auto scopes = m.values("scope");
    if (scopes.empty()) {
        scopes =
            user ? std::vector<std::string>{"publish", "yank", "owners"} : std::vector<std::string>{"publish", "yank"};
    }
    const auto secret = generate_token();
    tokens->push_back(Token{
        .name = *name, .sha256 = sha256_hex(secret), .scopes = scopes, .packages = m.values("package"), .user = user});
    // Checked by reading it back, so a bad --scope fails before anything is written.
    auto checked = parse_tokens(format_tokens(*tokens), file.string());
    if (!checked) {
        return forward_error(checked);
    }
    return config::write_private_file(file, format_tokens(*tokens)).transform([&] {
        term::status("Created", "token `{}`; it is shown only once:", *name);
        std::println("{}", secret);
        return 0;
    });
}

/// The administrator's changes are logged as made by `cx-registry`.
const Token kAdministrator{.name = "cx-registry", .sha256 = {}, .scopes = {}};

Result<int> cmd_user(const args::Matches& m) {
    const auto action = *m.positional(0);
    const path root{*m.positional(1)};
    const auto file = root / ".cx-registry" / "users.toml";
    auto users = owners::load_users(file);
    if (!users) {
        return forward_error(users);
    }
    if (action == "list") {
        auto names = users->users;
        std::ranges::sort(names);
        for (const auto& name : names) {
            std::println("{}", name);
        }
        return 0;
    }
    const auto name = m.positional(2);
    if (!name || !is_valid_name(*name)) {
        return fail("usage: `cx-registry user {} <ROOT> <NAME>` (letters, digits, `-` and `_`)", action);
    }
    const auto links_file = root / ".cx-registry" / "accounts.toml";
    auto links = fs::exists(links_file) ? fs::read_file(links_file).and_then([&](const std::string& t) {
        return accounts::parse_links(t, links_file.string());
    })
                                        : Result<accounts::Links>{accounts::Links{}};
    if (!links) {
        return forward_error(links);
    }
    if (action == "link") {
        const auto id = m.value("github-id").value_or("");
        if (id.empty() || !std::ranges::all_of(id, [](char c) { return c >= '0' && c <= '9'; })) {
            return fail("`cx-registry user link` needs `--github-id <N>`: the `id` of "
                        "https://api.github.com/users/<LOGIN>");
        }
        if (!users->has_user(*name)) {
            return fail("there is no user `{0}`; create it with `cx-registry user add {1} {0}`", *name, root.string());
        }
        links->insert_or_assign(id, *name);
        return fs::write_file(links_file, accounts::format_links(*links)).transform([&] {
            term::status("Linked", "user `{}` to the GitHub account {}", *name, id);
            return 0;
        });
    }
    const auto tokens_file = tokens_path(m, root);
    auto tokens = load_tokens(tokens_file);
    if (!tokens) {
        return forward_error(tokens);
    }
    if (action == "remove") {
        if (!users->has_user(*name)) {
            return fail("there is no user `{}` in `{}`", *name, file.string());
        }
        std::erase(users->users, *name);
        for (auto& team : users->teams) {
            std::erase(team.members, *name);
        }
        // Their tokens stop working; packages they owned keep their other owners.
        std::erase_if(*tokens, [&](const Token& t) { return t.user == *name; });
        return fs::write_file(file, owners::format_users(*users))
            .and_then([&] { return config::write_private_file(tokens_file, format_tokens(*tokens)); })
            .transform([&] {
                term::status("Removed", "user `{}` and their tokens", *name);
                return 0;
            });
    }
    if (action != "add") {
        return fail("unknown `cx-registry user` action `{}` (expected `add`, `list`, `remove` or `link`)", action);
    }
    if (users->has_user(*name)) {
        return fail("the user `{}` already exists; give them another token with `cx-registry token add {} --user {} "
                    "--name <NAME>`",
                    *name, root.string(), *name);
    }
    if (std::ranges::contains(*tokens, *name, &Token::name)) {
        return fail("a token named `{}` already exists; remove it first with `cx-registry token remove {} {}`", *name,
                    root.string(), *name);
    }
    users->users.push_back(*name);
    const auto secret = generate_token();
    tokens->push_back(Token{.name = *name,
                            .sha256 = sha256_hex(secret),
                            .scopes = {"publish", "yank", "owners"},
                            .packages = {},
                            .user = *name});
    return fs::write_file(file, owners::format_users(*users))
        .and_then([&] { return config::write_private_file(tokens_file, format_tokens(*tokens)); })
        .transform([&] {
            term::status("Created", "user `{}` with the token `{}`; it is shown only once:", *name, *name);
            std::println("{}", secret);
            return 0;
        });
}

Result<int> cmd_team(const args::Matches& m) {
    const auto action = *m.positional(0);
    const path root{*m.positional(1)};
    const auto file = root / ".cx-registry" / "users.toml";
    auto users = owners::load_users(file);
    if (!users) {
        return forward_error(users);
    }
    if (action == "list") {
        auto teams = users->teams;
        std::ranges::sort(teams, {}, &owners::Team::name);
        for (const auto& team : teams) {
            std::string members;
            for (const auto& member : team.members) {
                members += (members.empty() ? "" : ", ") + member;
            }
            std::println("{}  members={}", team.name, members);
        }
        return 0;
    }
    const auto name = m.positional(2);
    if (!name || !is_valid_name(*name)) {
        return fail("usage: `cx-registry team {} <ROOT> <NAME>` (letters, digits, `-` and `_`)", action);
    }
    if (action == "remove") {
        if (users->find_team(*name) == nullptr) {
            return fail("there is no team `{}` in `{}`", *name, file.string());
        }
        std::erase_if(users->teams, [&](const owners::Team& t) { return t.name == *name; });
        return fs::write_file(file, owners::format_users(*users)).transform([&] {
            term::status("Removed", "team `{}`", *name);
            return 0;
        });
    }
    if (action != "add") {
        return fail("unknown `cx-registry team` action `{}` (expected `add`, `list` or `remove`)", action);
    }
    auto it = std::ranges::find(users->teams, *name, &owners::Team::name);
    if (it == users->teams.end()) {
        users->teams.push_back({.name = *name, .members = {}});
        it = users->teams.end() - 1;
    }
    for (const auto& member : m.values("member")) {
        if (!users->has_user(member)) {
            return fail("there is no user `{0}`; create it with `cx-registry user add {1} {0}`", member, root.string());
        }
        if (!std::ranges::contains(it->members, member)) {
            it->members.push_back(member);
        }
    }
    return fs::write_file(file, owners::format_users(*users)).transform([&] {
        term::status("Updated", "team `{}`", *name);
        return 0;
    });
}

Result<int> cmd_scope(const args::Matches& m) {
    const auto action = *m.positional(0);
    const path root{*m.positional(1)};
    const auto file = root / ".cx-registry" / "scopes.toml";
    auto scopes = owners::load_scopes(file);
    if (!scopes) {
        return forward_error(scopes);
    }
    const auto joined = [](const std::vector<std::string>& names) {
        std::string out;
        for (const auto& name : names) {
            out += (out.empty() ? "" : ", ") + name;
        }
        return out;
    };
    if (action == "list") {
        for (const auto& [scope, names] : *scopes) {
            std::println("{}  owners={}", scope, joined(names));
        }
        return 0;
    }
    const auto scope = m.positional(2);
    if (!scope || (action != "add" && action != "remove")) {
        return fail("usage: `cx-registry scope add <ROOT> <SCOPE> --owner <OWNER>`, `cx-registry scope remove <ROOT> "
                    "<SCOPE> [--owner <OWNER>]` or `cx-registry scope list <ROOT>`");
    }
    const auto owners_given = m.values("owner");
    if (action == "add") {
        // The rules for a scope are those of a scoped package's name.
        if (const auto example = *scope + "/package"; !is_valid_name(*scope) || !is_valid_package_name(example)) {
            return fail("invalid scope `{}`: {}", *scope, package_name_rule(example));
        }
        // Index paths are lowercase, so `Acme/zlib` would be the file of `acme/zlib`.
        for (const auto& [existing, _] : *scopes) {
            if (existing != *scope && lower(existing) == lower(*scope)) {
                return fail("the scope `{}` already exists, and scopes can't differ only in case", existing);
            }
        }
        if (owners_given.empty()) {
            return fail("`cx-registry scope add` needs `--owner <OWNER>`: a user, or `team:<name>`");
        }
        auto users = owners::load_users(root / ".cx-registry" / "users.toml");
        if (!users) {
            return forward_error(users);
        }
        auto& list = (*scopes)[*scope];
        for (const auto& owner : owners_given) {
            if (auto ok = owners::check_owner(*users, owner); !ok) {
                return forward_error(ok);
            }
            if (!std::ranges::contains(list, owner)) {
                list.push_back(owner);
            }
        }
    } else {
        const auto it = scopes->find(*scope);
        if (it == scopes->end()) {
            return fail("there is no scope `{}` in `{}`", *scope, file.string());
        }
        for (const auto& owner : owners_given) {
            if (std::erase(it->second, owner) == 0) {
                return fail("`{}` is not an owner of the scope `{}`", owner, *scope);
            }
        }
        if (!owners_given.empty() && it->second.empty()) {
            return fail("the scope `{0}` would have no owners left; add another first, or remove the scope with "
                        "`cx-registry scope remove {1} {0}`",
                        *scope, root.string());
        }
        if (owners_given.empty()) {
            scopes->erase(it); // its packages stay published; nobody can add to them until it's created again
        }
    }
    const owners::Event event{.action = "scope-" + action,
                              .package = *scope,
                              .detail = joined(owners_given),
                              .user = {},
                              .token = kAdministrator.name};
    return fs::write_file(file, owners::format_scopes(*scopes))
        .and_then([&] { return owners::log(root / ".cx-registry" / "log.toml", event); })
        .transform([&] {
            term::status(action == "remove" && owners_given.empty() ? "Removed" : "Updated", "scope `{}`", *scope);
            return 0;
        });
}

Result<int> cmd_trust(const args::Matches& m) {
    const auto action = *m.positional(0);
    const path root{*m.positional(1)};
    const auto package = m.positional(2);
    const auto file = root / ".cx-registry" / "trusted-publishing.toml";
    auto settings =
        fs::exists(file)
            ? fs::read_file(file).and_then([&](const std::string& t) { return trusted::parse(t, file.string()); })
            : Result<trusted::Settings>{trusted::Settings{}};
    if (!settings) {
        return forward_error(settings);
    }
    if (action == "list") {
        if (settings->audience) {
            std::println("audience: {}", *settings->audience);
        }
        for (const auto& e : settings->entries) {
            if (!package || e.package == *package) {
                std::println("{}  {} {}{}{}", e.package, e.repository, e.workflow,
                             e.environment ? " environment=" + *e.environment : std::string{},
                             e.issuer == trusted::kGitHubIssuer ? std::string{} : " issuer=" + e.issuer);
            }
        }
        return 0;
    }
    if (!package || (action != "add" && action != "remove")) {
        return fail("usage: `cx-registry trust add|remove <ROOT> <PACKAGE> --github <OWNER/REPO> [--workflow <FILE>]` "
                    "or `cx-registry trust list <ROOT> [PACKAGE]`");
    }
    if (!is_valid_package_name(*package)) {
        return fail("invalid package name `{}`", *package);
    }
    const auto repository = m.value("github");
    if (action == "remove") {
        const auto before = settings->entries.size();
        std::erase_if(settings->entries, [&](const trusted::Entry& e) {
            return e.package == *package && (!repository || e.repository == *repository);
        });
        if (settings->entries.size() == before) {
            return fail("no trust entry for `{}`{}", *package,
                        repository ? std::format(" and `{}`", *repository) : std::string{});
        }
    } else {
        const auto workflow = m.value("workflow");
        if (!repository || !workflow || std::ranges::count(*repository, '/') != 1) {
            return fail("`cx-registry trust add` needs `--github <OWNER/REPO>` and `--workflow <FILE>` (the "
                        "workflow file in .github/workflows/, e.g. release.yml)");
        }
        if (const auto audience = m.value("audience")) {
            settings->audience = *audience;
        }
        if (!settings->audience) {
            return fail("trusted publishing needs the audience identity tokens are issued for: add "
                        "`--audience <HOST>`, the host clients reach the registry's `api` at (e.g. "
                        "cx.example.com)");
        }
        const auto issuer = m.value("issuer").value_or(std::string{trusted::kGitHubIssuer});
        if (const auto jwks = m.value("jwks")) {
            settings->jwks.insert_or_assign(issuer, *jwks);
        }
        std::erase_if(settings->entries, [&](const trusted::Entry& e) {
            return e.package == *package && e.issuer == issuer && e.repository == *repository &&
                   e.workflow == *workflow;
        });
        settings->entries.push_back({.package = *package,
                                     .issuer = issuer,
                                     .repository = *repository,
                                     .workflow = *workflow,
                                     .environment = m.value("environment")});
    }
    return fs::write_file(file, trusted::format(*settings)).transform([&] {
        term::status(action == "add" ? "Trusted" : "Removed", "{} for `{}`",
                     repository ? std::format("`{}`", *repository) : std::string{"every identity"}, *package);
        return 0;
    });
}

Result<int> cmd_owner(const args::Matches& m) {
    const auto action = *m.positional(0);
    const path root{*m.positional(1)};
    const auto package = *m.positional(2);
    const auto owner = m.positional(3);
    const auto file = root / ".cx-registry" / "owners.toml";
    auto table = owners::load_owners(file);
    if (!table) {
        return forward_error(table);
    }
    if (action == "list") {
        if (const auto it = table->find(package); it != table->end()) {
            for (const auto& name : it->second) {
                std::println("{}", name);
            }
        }
        if (const std::string scope{package_scope(package)}; !scope.empty()) {
            auto scopes = owners::load_scopes(root / ".cx-registry" / "scopes.toml");
            if (!scopes) {
                return forward_error(scopes);
            }
            if (const auto it = scopes->find(scope); it != scopes->end()) {
                for (const auto& name : it->second) {
                    std::println("{} (scope {})", name, scope);
                }
            }
        }
        return 0;
    }
    if (!owner || (action != "add" && action != "remove")) {
        return fail("usage: `cx-registry owner add|remove <ROOT> <PACKAGE> <OWNER>`");
    }
    auto& list = (*table)[package];
    if (action == "add") {
        auto users = owners::load_users(root / ".cx-registry" / "users.toml");
        if (!users) {
            return forward_error(users);
        }
        if (auto ok = owners::check_owner(*users, *owner); !ok) {
            return forward_error(ok);
        }
        if (!std::ranges::contains(list, *owner)) {
            list.push_back(*owner);
        }
    } else {
        if (!std::ranges::contains(list, *owner)) {
            return fail("`{}` is not an owner of `{}`", *owner, package);
        }
        // The administrator may leave a package without owners; then only they can change it.
        std::erase(list, *owner);
        if (list.empty()) {
            table->erase(package);
        }
    }
    const owners::Event event{.action = action == "add" ? "owner-add" : "owner-remove",
                              .package = package,
                              .detail = *owner,
                              .user = {},
                              .token = kAdministrator.name};
    return fs::write_file(file, owners::format_owners(*table))
        .and_then([&] { return owners::log(root / ".cx-registry" / "log.toml", event); })
        .transform([&] {
            term::status("Updated", "the owners of `{}`", package);
            return 0;
        });
}

} // namespace

Result<void> serve(Registry& registry, const std::string& host, std::uint16_t port, unsigned threads) {
    return net::listen(host, port).and_then([&](const net::Listener& listener) -> Result<void> {
        const bool v6 = host.find(':') != std::string::npos;
        term::status("Listening", "on http://{}{}{}:{}", v6 ? "[" : "", host, v6 ? "]" : "", listener.port);
        // Connections wait here for a free thread. Never more than a few: the others wait in the
        // system's own queue, where they cost nothing.
        std::mutex lock;
        std::condition_variable changed;
        std::deque<net::Socket> waiting;
        const std::size_t most = std::size_t{threads} * 2;
        // std::thread, not std::jthread: Apple's libc++ only has jthread behind -fexperimental-library.
        std::vector<std::thread> workers;
        for (unsigned i = 0; i < threads; ++i) {
            workers.emplace_back([&] {
                for (;;) {
                    std::unique_lock guard{lock};
                    changed.wait(guard, [&] { return !waiting.empty(); });
                    const auto connection = std::move(waiting.front());
                    waiting.pop_front();
                    guard.unlock();
                    changed.notify_all();
                    handle_connection(registry, connection);
                }
            });
        }
        // The clients refuse a list of files that has expired, so it is signed again long before that.
        workers.emplace_back([&registry] {
            for (;;) {
                std::this_thread::sleep_for(kListRenewal);
                if (auto renewed = registry.renew_file_list(time::system_now()); !renewed) {
                    term::warn(std::format("could not sign `{}` again: {}", kFileList, renewed.error().message()));
                }
            }
        });
        // The loop only ends with the process, and so do the threads.
        for (;;) {
            auto connection = net::accept(listener, kTimeoutSeconds);
            if (!connection) {
                term::warn(connection.error().message());
                std::this_thread::sleep_for(std::chrono::milliseconds{100}); // e.g. out of file descriptors
                continue;
            }
            std::unique_lock guard{lock};
            changed.wait(guard, [&] { return waiting.size() < most; });
            waiting.push_back(std::move(*connection));
            guard.unlock();
            changed.notify_all();
        }
    });
}

std::vector<args::Command> command_table() {
    auto all = commands();
    for (auto& c : all) {
        c.program = "cx-registry";
        cli::command_docs::attach(c);
    }
    return all;
}

Result<int> run(std::span<const std::string> args) {
    if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
        std::print("{}", usage());
        return args.empty() ? 1 : 0;
    }
    if (args[0] == "--version" || args[0] == "-V") {
        std::println("cx-registry {}", kVersion);
        return 0;
    }
    const auto all = command_table();
    const auto command = std::ranges::find(all, args[0], &args::Command::name);
    if (command == all.end()) {
        return fail("unknown command `{}`; run `cx-registry --help`", args[0]);
    }
    const auto rest = args.subspan(1);
    if (std::ranges::contains(rest, std::string{"--help"}) || std::ranges::contains(rest, std::string{"-h"})) {
        std::print("{}", args::help(*command, {}, std::ranges::contains(rest, std::string{"--help"})));
        return 0;
    }
    return args::parse(*command, rest).and_then([&](const args::Matches& m) -> Result<int> {
        if (command->name == "init") {
            return cmd_init(m);
        }
        if (command->name == "serve") {
            return cmd_serve(m);
        }
        // The others may change the same files as a running server.
        const auto action = m.positional(0).value_or("");
        std::optional<FileLock> lock;
        if (action != "list" && m.positional(1) && fs::exists(path{*m.positional(1)} / "config.toml")) {
            auto locked = lock_data_dir(*m.positional(1));
            if (!locked) {
                return forward_error(locked);
            }
            lock.emplace(std::move(*locked));
        }
        if (command->name == "user") {
            return cmd_user(m);
        }
        if (command->name == "team") {
            return cmd_team(m);
        }
        if (command->name == "owner") {
            return cmd_owner(m);
        }
        if (command->name == "scope") {
            return cmd_scope(m);
        }
        if (command->name == "trust") {
            return cmd_trust(m);
        }
        return cmd_token(m);
    });
}

} // namespace cx::registry::server
