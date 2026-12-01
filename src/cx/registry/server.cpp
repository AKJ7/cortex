#include "cx/registry/server.hpp"

#include "cx/cli/args.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/publish.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/net.hpp"
#include "cx/support/term.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <print>
#include <random>
#include <ranges>
#include <system_error>

namespace cx::registry::server {
namespace {

using std::filesystem::path;

constexpr std::size_t kMaxHead = 64U << 10U;
/// How much larger than the upload limit an uploaded archive may be once decompressed.
constexpr std::size_t kMaxUnpackedRatio = 16;
constexpr int kTimeoutSeconds = 30;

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
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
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
                                             {"packages", Kind::StringArray}},
                                            "tokens file", origin);
            if (!view) {
                return forward_error(view);
            }
            Token token{.name = view->string("name").value_or(""),
                        .sha256 = lower(view->string("sha256").value_or("")),
                        .scopes = view->strings("scopes"),
                        .packages = view->strings("packages")};
            if (token.name.empty() || token.sha256.size() != 64) {
                return fail("in `{}`: every `[[token]]` needs a `name` and the `sha256` of the token", origin);
            }
            for (const auto& scope : token.scopes) {
                if (scope != "publish" && scope != "yank") {
                    return fail("in `{}`: token `{}` has the unknown scope `{}` (expected `publish` or `yank`)",
                                origin, token.name, scope);
                }
            }
            out.push_back(std::move(token));
        }
        return out;
    });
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

Result<Registry> Registry::open(Options options) {
    if (!fs::is_regular_file(options.root / "config.toml")) {
        return fail("`{}` has no config.toml; create the registry with `cx-registry init {}`",
                    options.root.string(), options.root.string());
    }
    if (options.tokens_file.empty()) {
        options.tokens_file = options.root / ".cx-registry" / "tokens.toml";
    }
    return Index::open(options.root.string()).and_then([&](Index index) {
        // The search list, built once; publish and yank keep it current.
        return collect_search_entries(options.root).transform([&](std::vector<SearchEntry> search) {
            return Registry{std::move(options), std::move(index), std::move(search)};
        });
    });
}

HttpResponse Registry::handle(const HttpRequest& request) {
    if (request.method == "GET" || request.method == "HEAD") {
        if (request.target == "/api/v1/search") {
            return search(request);
        }
        return get_file(request); // HEAD: serialize() leaves the body out
    }
    const auto parts = split_path(request.target);
    if (request.method != "PUT") {
        return {.status = 405, .headers = {{"Allow", "GET, HEAD, PUT"}}, .body = {}};
    }
    if (parts.size() < 5 || parts.size() > 6 || parts[0] != "api" || parts[1] != "v1" || parts[2] != "packages") {
        return text(404, "not found; the API is PUT /api/v1/packages/<name>/<version>[/yank|/unyank]");
    }
    const auto& name = parts[3];
    if (!is_valid_package_name(name)) {
        return text(400, std::format("invalid package name `{}`", name));
    }
    auto version = Version::parse(parts[4]);
    if (!version) {
        return text(400, std::format("invalid version `{}`: {}", parts[4], version.error().message()));
    }
    if (parts.size() == 5) {
        return publish(request, name, *version);
    }
    if (parts[5] != "yank" && parts[5] != "unyank") {
        return text(404, std::format("unknown action `{}` (expected `yank` or `unyank`)", parts[5]));
    }
    return yank(request, name, *version, parts[5] == "yank");
}

HttpResponse Registry::get_file(const HttpRequest& request) {
    const auto parts = split_path(request.target);
    if (parts.empty()) {
        return text(200, std::format("cx-registry {}", kVersion));
    }
    path file = options_.root;
    for (const auto& part : parts) {
        // Nothing outside the index, and no dot files (the tokens file lives in .cx-registry/).
        if (part.starts_with('.') || part.find('\\') != std::string::npos || part.find('%') != std::string::npos) {
            return text(404, "not found");
        }
        file /= part;
    }
    if (!fs::is_regular_file(file)) {
        return text(404, "not found");
    }
    auto content = fs::read_file(file);
    if (!content) {
        return text(500, content.error().message());
    }
    const auto etag = std::format("\"{}\"", fs::hex(fs::fnv1a(*content)));
    const bool archive = file.extension() == ".gz";
    HttpResponse response{.status = 200,
                          .headers = {{"ETag", etag},
                                      {"Content-Type", archive ? "application/gzip" : "text/plain; charset=utf-8"}},
                          .body = std::move(*content)};
    if (request.header("if-none-match") == etag) {
        response.status = 304;
        response.body.clear();
    }
    return response;
}

std::optional<HttpResponse> Registry::authorize(const HttpRequest& request, std::string_view scope,
                                                const std::string& package) {
    const auto unauthorized = [](std::string message) {
        auto response = text(401, std::move(message));
        response.headers.emplace_back("WWW-Authenticate", "Bearer");
        return response;
    };
    const auto header = request.header("authorization");
    if (!header || !header->starts_with("Bearer ") || header->size() <= 7) {
        return unauthorized("this registry needs a token (Authorization: Bearer <token>)");
    }
    const auto hash = sha256_hex(header->substr(7));
    // Read on every request, so `cx-registry token add` takes effect without a restart.
    auto tokens = fs::exists(options_.tokens_file)
                      ? fs::read_file(options_.tokens_file).and_then([&](const std::string& t) {
                            return parse_tokens(t, options_.tokens_file.string());
                        })
                      : Result<std::vector<Token>>{std::vector<Token>{}};
    if (!tokens) {
        term::warn(tokens.error().message());
        return text(500, "the server's tokens file is invalid");
    }
    const auto token = std::ranges::find(*tokens, hash, &Token::sha256);
    if (token == tokens->end()) {
        return unauthorized("the token was not accepted");
    }
    if (!std::ranges::contains(token->scopes, scope)) {
        return text(403, std::format("token `{}` may not {}", token->name, scope));
    }
    if (!token->packages.empty() &&
        std::ranges::none_of(token->packages, [&](const std::string& p) { return fs::glob_match(p, package); })) {
        return text(403, std::format("token `{}` may not {} `{}`", token->name, scope, package));
    }
    return std::nullopt;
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
    return {.status = 200,
            .headers = {{"Content-Type", "text/plain; charset=utf-8"}},
            .body = serialize_search_file(rank(search_, query, limit))};
}

Result<void> Registry::refresh_search(const std::string& name) {
    const auto file = options_.root / index_path(name);
    return update_search_file(options_.root, name)
        .and_then([&] { return sign(options_.root / kSearchFile); })
        .and_then([&] { return fs::read_file(file); })
        .and_then([&](const std::string& text) { return parse_index_file(text, name, file.string()); })
        .transform([&](const std::vector<IndexVersion>& versions) {
            std::erase_if(search_, [&](const SearchEntry& e) { return e.name == name; });
            if (auto entry = search_entry(name, versions)) {
                search_.push_back(std::move(*entry));
            }
        });
}

Result<void> Registry::sign(const path& file) {
    if (!options_.signing_key) {
        return {};
    }
    return fs::read_file(file).and_then([&](const std::string& content) {
        return fs::write_file(file.string() + ".sig", signing::sign(content, *options_.signing_key));
    });
}

HttpResponse Registry::publish(const HttpRequest& request, const std::string& name, const Version& version) {
    if (auto denied = authorize(request, "publish", name)) {
        return *denied;
    }
    // The body: u32 LE length, the index entry, u32 LE length, the archive.
    const std::string_view body = request.body;
    if (body.size() < 8) {
        return text(400, "malformed upload: expected the index entry and the archive");
    }
    const auto entry_size = get_le32(body, 0);
    if (body.size() < 8 + std::size_t{entry_size} || get_le32(body, 4 + entry_size) != body.size() - 8 - entry_size) {
        return text(400, "malformed upload: the lengths don't match the body");
    }
    const auto entry_text = body.substr(4, entry_size);
    const auto archive = body.substr(8 + entry_size);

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

    const auto index_file = options_.root / index_path(name);
    if (fs::exists(index_file)) {
        auto existing = fs::read_file(index_file).and_then([&](const std::string& t) {
            return parse_index_file(t, name, index_file.string());
        });
        if (!existing) {
            return text(500, existing.error().message());
        }
        if (std::ranges::contains(*existing, version, &IndexVersion::version)) {
            return text(409, std::format("{} {} is already published; a version can't be replaced (publish a new "
                                         "version)",
                                         name, version));
        }
    }

    // Unpack the archive and check that its cx.toml says what the entry says.
    const auto prefix = std::format("{}-{}", name, version);
    const TempDir tmp{options_.root / ".cx-registry" / "tmp" / std::format("{}-{}", prefix, fs::hex(fs::fnv1a(checksum)))};
    if (auto cleared =
            fs::remove_all(tmp.get()).and_then([&](std::uintmax_t) { return fs::create_directories(tmp.get()); });
        !cleared) {
        return text(500, cleared.error().message());
    }
    // An upload is untrusted: a small archive mustn't unpack into gigabytes.
    const auto unpacked =
        archive::extract_tar_gz(archive, tmp.get(), {.limit = kMaxUnpackedRatio * options_.max_upload});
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
    if (serialize_index_version(*expected) != serialize_index_version(entry)) {
        return text(400, "the index entry doesn't match the package's cx.toml (its dependencies, features or "
                         "build scripts differ); publish with `cx publish`");
    }

    const PackageArchive package{
        .path = prefix + ".tar.gz", .bytes = std::string{archive}, .checksum = checksum, .files = 0};
    auto published =
        publish_static(index_, name, package, *expected).and_then([&] { return sign(index_file); }).and_then([&] {
            return refresh_search(name);
        });
    if (!published) {
        return text(500, published.error().message());
    }
    std::println(stderr, "published {} {}", name, version);
    return text(201, std::format("published {} {}", name, version));
}

HttpResponse Registry::yank(const HttpRequest& request, const std::string& name, const Version& version,
                            bool yanked) {
    if (auto denied = authorize(request, "yank", name)) {
        return *denied;
    }
    const auto file = options_.root / index_path(name);
    if (!fs::exists(file)) {
        return text(404, std::format("`{}` is not in this registry", name));
    }
    auto updated = fs::read_file(file)
                       .and_then([&](const std::string& t) { return set_yanked(t, version, yanked); });
    if (!updated) {
        return text(404, updated.error().message());
    }
    auto written = fs::write_file(file, *updated).and_then([&] { return sign(file); }).and_then([&] {
        return refresh_search(name);
    });
    if (!written) {
        return text(500, written.error().message());
    }
    std::println(stderr, "{} {} {}", yanked ? "yanked" : "un-yanked", name, version);
    return text(200, std::format("{} {} {}", yanked ? "yanked" : "un-yanked", name, version));
}

// --- the connection loop ------------------------------------------------------

namespace {

/// Reads one request, answers it and closes the connection.
void handle_connection(Registry& registry, const net::Socket& socket) {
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

Result<std::vector<Token>> load_tokens(const path& file) {
    if (!fs::exists(file)) {
        return std::vector<Token>{};
    }
    return fs::read_file(file).and_then([&](const std::string& t) { return parse_tokens(t, file.string()); });
}

const args::Option kTokens{"tokens", 0, "FILE", "The tokens file (default: <ROOT>/.cx-registry/tokens.toml)"};
const args::Option kKey{"signing-key", 0, "FILE", "Sign index files with this key (from `cx index keygen`)"};

std::vector<args::Command> commands() {
    return {
        {"init",
         "Create a registry in a directory: its config.toml, with `dl` and `api`",
         {{"ROOT", "The index directory", true}},
         {{"url", 0, "URL", "The address clients use, e.g. https://cx.example.com (default: `api` relative to the index)"},
          kKey},
         std::nullopt},
        {"serve",
         "Serve the registry and its publish API",
         {{"ROOT", "The index directory", true}},
         {{"listen", 0, "HOST:PORT", "Where to listen (default: 127.0.0.1:8080; port 0 picks a free one)"},
          kTokens,
          kKey,
          {"max-upload", 0, "MIB", "The largest accepted upload, in MiB (default: 64)"}},
         std::nullopt},
        {"token",
         "Manage publish tokens: `token add|list|remove`",
         {{"ACTION", "add, list or remove", true},
          {"ROOT", "The index directory", true},
          {"NAME", "The token's name (remove)", false}},
         {{"name", 0, "NAME", "The new token's name (add)"},
          {"scope", 0, "SCOPE", "publish or yank (repeatable; default: both)", true},
          {"package", 0, "GLOB", "Only for these packages (repeatable; default: all)", true},
          kTokens},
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
    return Registry::open(std::move(options)).and_then([&](Registry registry) {
        return serve(registry, listen_at->first, listen_at->second).transform([] { return 0; });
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
            std::println("{}  scopes={}  packages={}", t.name, scopes, packages.empty() ? "*" : packages);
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
    if (!name || !is_valid_package_name(*name)) {
        return fail("`cx-registry token add` needs `--name <NAME>` (letters, digits, `-` and `_`)");
    }
    if (std::ranges::contains(*tokens, *name, &Token::name)) {
        return fail("a token named `{}` already exists; remove it first with `cx-registry token remove {} {}`", *name,
                    root.string(), *name);
    }
    auto scopes = m.values("scope");
    if (scopes.empty()) {
        scopes = {"publish", "yank"};
    }
    const auto secret = generate_token();
    tokens->push_back(Token{.name = *name, .sha256 = sha256_hex(secret), .scopes = scopes, .packages = m.values("package")});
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

} // namespace

Result<void> serve(Registry& registry, const std::string& host, std::uint16_t port) {
    return net::listen(host, port).and_then([&](const net::Listener& listener) -> Result<void> {
        const bool v6 = host.find(':') != std::string::npos;
        term::status("Listening", "on http://{}{}{}:{}", v6 ? "[" : "", host, v6 ? "]" : "", listener.port);
        for (;;) {
            auto connection = net::accept(listener, kTimeoutSeconds);
            if (!connection) {
                term::warn(connection.error().message());
                continue;
            }
            handle_connection(registry, *connection);
        }
    });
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
    const auto all = commands();
    const auto command = std::ranges::find(all, args[0], &args::Command::name);
    if (command == all.end()) {
        return fail("unknown command `{}`; run `cx-registry --help`", args[0]);
    }
    const auto rest = args.subspan(1);
    if (std::ranges::contains(rest, std::string{"--help"}) || std::ranges::contains(rest, std::string{"-h"})) {
        std::print("{}", args::help(*command));
        return 0;
    }
    return args::parse(*command, rest).and_then([&](const args::Matches& m) -> Result<int> {
        if (command->name == "init") {
            return cmd_init(m);
        }
        if (command->name == "serve") {
            return cmd_serve(m);
        }
        return cmd_token(m);
    });
}

} // namespace cx::registry::server
