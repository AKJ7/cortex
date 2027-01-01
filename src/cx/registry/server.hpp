/**
 * @file server.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx-registry`: a small self-hosted registry server.
 *
 * It serves a static index directory (the same layout `cx publish --index` writes
 * and any static web server can serve) and implements the publish API of
 * docs/src/publishing.md on top of it:
 *
 *   GET/HEAD /<index file>, /<file>.sig, /config.toml, /archives/...   (ETag + 304)
 *   GET/HEAD /, /packages/<name>/, /source/<name>/<version>/...        web pages (see web.hpp)
 *   PUT /api/v1/packages/<name>/<version>              publish (token scope `publish`)
 *   PUT /api/v1/packages/<name>/<version>/yank|unyank  (token scope `yank`)
 *   GET /api/v1/search?q=<text>&limit=<n>             search, answered as
 *                                                      a search.toml (see search.hpp)
 *   PUT /api/v1/packages/<name>/<version>/check       records a build result (token scope `check`)
 *   GET /api/v1/checks/pending?platform=<name>        versions without a result there (scope `check`)
 *   GET /login, /account, ...                         accounts through GitHub (server_account.cpp)
 *   GET|PUT|DELETE /api/v1/packages/<name>/owners      package owners (see owners.hpp)
 *   POST /api/v1/trusted-publishing/token             a CI identity token traded for a
 *                                                      short-lived publish token
 *                                                      (trusted_publishing.hpp)
 *
 * Uploads are checked before anything is written: the checksum, the archive's
 * cx.toml (name and version as in the URL) and an index entry that matches what
 * that cx.toml says. A published version is never replaced. With a signing key,
 * every changed index file is signed again. Tokens are stored as SHA-256 hashes.
 *
 * Several threads handle requests. Checking an upload runs next to everything else; changing the
 * registry (publishing, yanking, owners) happens one at a time, under a lock that `cx-registry`'s other
 * commands take, too. Run one server per index directory: the search list, the pages and the
 * publishers' quotas are kept in memory. There is no TLS: put it behind a reverse proxy.
 */
#pragma once

#include "cx/cli/args.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/jwt.hpp"
#include "cx/formats/signing.hpp"
#include "cx/registry/accounts.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/quota.hpp"
#include "cx/registry/search.hpp"
#include "cx/registry/storage.hpp"
#include "cx/registry/trusted_publishing.hpp"
#include "cx/registry/web.hpp"
#include "cx/support/error.hpp"
#include "cx/support/lock.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::registry::server {

struct HttpRequest {
    std::string method;
    std::string target; // the path, without the query string
    std::string query = {};                                  // after `?`, still percent-encoded
    std::map<std::string, std::string, std::less<>> headers; // names lower-cased
    std::string body;

    [[nodiscard]] std::optional<std::string> header(std::string_view name) const;
};

struct HttpResponse {
    int status = 200;
    std::vector<std::pair<std::string, std::string>> headers = {};
    std::string body = {};
};

/// Parses a request line and its headers (the text before the empty line).
Result<HttpRequest> parse_head(std::string_view head);

/// The response as sent, with `Content-Length` and `Connection: close`. Without
/// `include_body` (HEAD), the body is left out but its length is still announced.
std::string serialize(const HttpResponse& response, bool include_body = true);

/// One entry of the tokens file.
struct Token {
    std::string name;
    std::string sha256;               // of the token, hex
    std::vector<std::string> scopes;  // "publish", "yank", "owners", "check"
    std::vector<std::string> packages = {}; // globs; empty: every package
    /** The user it belongs to: then only that user's packages, too. */
    std::optional<std::string> user = std::nullopt;
};

/// Reads a tokens file (`[[token]]` tables). `origin` names it in errors.
Result<std::vector<Token>> parse_tokens(std::string_view text, std::string_view origin);

/**
 * @brief Reads a tokens file from disk.
 *
 * @param file Its path
 * @return The tokens, none if the file doesn't exist, or an error for a malformed file
 */
Result<std::vector<Token>> load_tokens(const std::filesystem::path& file);

/// Writes tokens as a tokens file.
std::string format_tokens(const std::vector<Token>& tokens);

/// A new random token ("cxr_" and 64 hex digits).
std::string generate_token();

struct Options {
    std::filesystem::path root;        // the index directory
    std::filesystem::path tokens_file; // default: <root>/.cx-registry/tokens.toml
    std::optional<signing::SecretKey> signing_key = std::nullopt;
    std::size_t max_upload = 64U << 20U;
    /** What each publisher may store and upload. */
    QuotaLimits limits = {};
    /** Accounts through GitHub, with the OAuth app's secret; needs `public_url`. */
    std::optional<accounts::Settings> github = std::nullopt;
    /** The registry's address without a final slash, for GitHub to send browsers back to. */
    std::string public_url = {};
    /** Sends the requests to GitHub. */
    accounts::Fetch fetch = http::get;
};

/// One parameter of a query string (`a=1&q=x+y`), percent-decoded; nullopt if absent.
std::optional<std::string> query_param(std::string_view query, std::string_view key);

/**
 * @brief Splits what follows `/api/v1/packages/`: the package's name, scoped or not, and the rest.
 *
 * @param parts The path's parts, e.g. {"acme", "zlib", "1.3.1", "yank"}
 * @return The name ("acme/zlib") and the parts after it ({"1.3.1", "yank"})
 */
std::pair<std::string, std::vector<std::string>> split_api_path(std::span<const std::string> parts);

/// The request handling, without sockets. handle() may be called from several threads.
class Registry {
public:
    /**
     * @brief Opens a registry.
     *
     * @param options The index directory (with `config.toml` and `.cx-registry/`) and settings
     * @param storage Where the index's public files are; none: in the index directory
     * @return The registry, or an error if the directory is no registry or a file in it is malformed
     */
    static Result<Registry> open(Options options, std::unique_ptr<Storage> storage = nullptr);

    HttpResponse handle(const HttpRequest& request);

    [[nodiscard]] std::size_t max_upload() const { return options_.max_upload; }

    /**
     * @brief Signs the list of the registry's files (`files.toml`) again, so that it doesn't expire.
     *
     * Without a signing key it does nothing. A registry without a list gets one, of the files whose signatures
     * are the key's.
     *
     * @param now When it is signed (Unix seconds)
     * @return Nothing, or an error if the files can't be read or written
     */
    Result<void> renew_file_list(std::int64_t now);

private:
    explicit Registry(Options options, Index index, std::unique_ptr<Storage> storage, std::unique_ptr<Quota> quota,
                      std::unique_ptr<Web> web, std::vector<SearchEntry> search)
        : options_(std::move(options)), index_(std::move(index)), storage_(std::move(storage)),
          quota_(std::move(quota)), web_(std::move(web)), search_(std::move(search)) {}

    HttpResponse route(const HttpRequest& request);

    HttpResponse get_file(const HttpRequest& request);
    HttpResponse web_page(const HttpRequest& request);
    HttpResponse search(const HttpRequest& request) const;
    /// After a package's index file changed: its search.toml line (signed) and search_.
    Result<void> refresh_search(const std::string& name);
    HttpResponse publish(const HttpRequest& request, const std::string& name, const Version& version);
    /** `PUT .../check`: `platform = "linux-x86_64"` and `ok = true`, recorded in checks.toml. */
    HttpResponse record_check(const HttpRequest& request, const std::string& name, const Version& version);
    /** `GET /api/v1/checks/pending`: the versions nobody has built on a platform, oldest first. */
    HttpResponse pending_checks(const HttpRequest& request);
    /** The account pages (server_account.cpp). */
    HttpResponse account(const HttpRequest& request);
    HttpResponse login_callback(const HttpRequest& request);
    HttpResponse account_add_token(const HttpRequest& request, const accounts::Session& session);
    HttpResponse account_page(const accounts::Session& session,
                              const std::optional<std::pair<std::string, std::string>>& fresh);
    /** What the log says about changes made on the website. */
    static Token web_token(const accounts::Session& session);
    HttpResponse yank(const HttpRequest& request, const std::string& name, const Version& version, bool yanked);
    /** GET, PUT (add) and DELETE (remove) of a package's owners. */
    HttpResponse owners(const HttpRequest& request, const std::string& name);
    /** `POST /api/v1/trusted-publishing/token`: a CI identity token traded for a publish token. */
    HttpResponse trusted_token(const HttpRequest& request);
    /** An issuer's signing keys: cached, read again when `refresh` (a key the cache doesn't have). */
    Result<std::vector<jwt::Key>> issuer_keys(const std::string& issuer, const trusted::Settings& settings,
                                              bool refresh);
    /// The request's token if it may use `scope` on `package`, else the error response.
    std::expected<Token, HttpResponse> authorize(const HttpRequest& request, std::string_view scope,
                                                 const std::string& package);
    /** nullopt if the token's user may change `package` (or it has no user), else the error response. */
    std::optional<HttpResponse> check_owner(const Token& token, const std::string& package, bool exists);
    /** Records an action in `.cx-registry/log.toml`; a failure is only a warning. */
    void log(std::string action, const std::string& package, std::string detail, const Token& token,
             std::optional<std::uint64_t> size = std::nullopt);
    /** A package's versions as stored: none if it isn't in the registry. */
    [[nodiscard]] Result<std::vector<IndexVersion>> versions_of(const std::string& name) const;
    /** Held while the registry's files change, by one thread and one process at a time. */
    struct WriteLock {
        std::unique_lock<std::mutex> thread;
        FileLock process;
    };
    Result<WriteLock> lock_writes();
    [[nodiscard]] std::filesystem::path data_dir() const { return options_.root / ".cx-registry"; }
    Result<void> sign(const std::string& key);

    /** @brief A token issued by trusted publishing; it exists only in this process. */
    struct Issued {
        std::string sha256;
        std::vector<std::string> packages;
        std::int64_t expires = 0;
        /** Who it was issued to, for the log. */
        std::string identity;
    };

    /** The locks, on the heap so that a Registry can be moved. */
    struct Locks {
        std::mutex writes;
        std::shared_mutex search;
        std::mutex tokens; // jwks_ and issued_
    };

    Options options_;
    Index index_;
    std::unique_ptr<Storage> storage_;
    std::unique_ptr<Quota> quota_;
    std::unique_ptr<Web> web_;
    std::unique_ptr<Locks> locks_ = std::make_unique<Locks>();
    std::vector<SearchEntry> search_; // every package, for GET /api/v1/search
    std::map<std::string, std::vector<jwt::Key>> jwks_ = {}; // by issuer
    std::vector<Issued> issued_ = {};
    std::unique_ptr<accounts::Sessions> sessions_ = std::make_unique<accounts::Sessions>();
};

/**
 * @brief Accepts connections and answers them with `registry` until the process is stopped.
 *
 * Prints the address it listens on (with the bound port).
 *
 * @param registry The registry
 * @param host The address to listen on
 * @param port The port; 0 picks a free one
 * @param threads How many connections are handled at the same time
 * @return An error if it can't listen
 */
Result<void> serve(Registry& registry, const std::string& host, std::uint16_t port, unsigned threads);

/**
 * @brief `cx-registry`'s commands, with their long descriptions, for its help and cx's reference.
 *
 * @return The commands, each with `program` set to `cx-registry`
 */
std::vector<args::Command> command_table();

/// `cx-registry <command> ...` (the arguments after the program name). Errors are
/// printed by the caller, cli::registry_main.
Result<int> run(std::span<const std::string> args);

} // namespace cx::registry::server
