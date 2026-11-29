#include "test.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/server.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <random>

using namespace cx;
using namespace cx::registry;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void put_le32(std::string& out, std::size_t value) {
    for (int i = 0; i < 4; ++i) {
        out += static_cast<char>((value >> (8 * i)) & 0xFFU);
    }
}

std::string upload_body(std::string_view entry, std::string_view archive) {
    std::string body;
    put_le32(body, entry.size());
    body += entry;
    put_le32(body, archive.size());
    body += archive;
    return body;
}

server::HttpRequest put(std::string target, std::string token, std::string body = {}) {
    server::HttpRequest r{.method = "PUT", .target = std::move(target), .headers = {}, .body = std::move(body)};
    if (!token.empty()) {
        r.headers.emplace("authorization", "Bearer " + token);
    }
    return r;
}

} // namespace

TEST_CASE("server: HTTP requests and responses") {
    const auto request = server::parse_head("PUT /api/v1/packages/a/1.0.0?x=1 HTTP/1.1\r\nHost: h\r\n"
                                            "Content-Length: 12\r\nAuthorization: Bearer abc\r\n");
    REQUIRE_OK(request);
    CHECK_EQ(request->method, "PUT");
    CHECK_EQ(request->target, "/api/v1/packages/a/1.0.0");
    CHECK_EQ(request->header("content-length"), std::optional<std::string>{"12"});
    CHECK_EQ(request->header("Authorization"), std::optional<std::string>{"Bearer abc"});
    CHECK_ERR(server::parse_head("nonsense\r\n"));
    CHECK_ERR(server::parse_head("GET / HTTP/1.1\r\nno colon\r\n"));

    const server::HttpResponse response{.status = 404, .headers = {{"X", "y"}}, .body = "gone\n"};
    CHECK_EQ(server::serialize(response),
             "HTTP/1.1 404 Not Found\r\nX: y\r\nContent-Length: 5\r\nConnection: close\r\n\r\ngone\n");
    CHECK(server::serialize(response, false).ends_with("\r\n\r\n"));
}

TEST_CASE("server: tokens files") {
    const std::vector<server::Token> tokens{
        {.name = "ci", .sha256 = std::string(64, 'a'), .scopes = {"publish"}, .packages = {"core-*"}},
        {.name = "admin", .sha256 = std::string(64, 'b'), .scopes = {"publish", "yank"}, .packages = {}}};
    const auto parsed = server::parse_tokens(server::format_tokens(tokens), "tokens.toml");
    REQUIRE_OK(parsed);
    REQUIRE(parsed->size() == 2u);
    CHECK_EQ((*parsed)[0].packages, std::vector<std::string>{"core-*"});
    CHECK_EQ((*parsed)[1].scopes, (std::vector<std::string>{"publish", "yank"}));
    CHECK_ERR(server::parse_tokens("[[token]]\nname = \"x\"\nsha256 = \"short\"\n", "t"));
    CHECK_ERR(server::parse_tokens(std::format("[[token]]\nname = \"x\"\nsha256 = \"{}\"\nscopes = [\"admin\"]\n",
                                               std::string(64, 'a')),
                                   "t"));
    const auto token = server::generate_token();
    CHECK(token.starts_with("cxr_"));
    CHECK_EQ(token.size(), 68u);
    CHECK(token != server::generate_token());
}

TEST_CASE("server: serving, publishing and yanking") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    const auto publisher = std::string{"pub-token"};
    const auto yanker = std::string{"yank-token"};
    REQUIRE_OK(fs::write_file(root / ".cx-registry" / "tokens.toml",
                              server::format_tokens({{.name = "pub",
                                                      .sha256 = sha256_hex(publisher),
                                                      .scopes = {"publish"},
                                                      .packages = {"pk*"}},
                                                     {.name = "yank",
                                                      .sha256 = sha256_hex(yanker),
                                                      .scopes = {"yank"},
                                                      .packages = {}}})));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    auto& reg = *opened;

    // Static files, with ETags; nothing hidden is served.
    const auto config = reg.handle({.method = "GET", .target = "/config.toml", .headers = {}, .body = {}});
    CHECK_EQ(config.status, 200);
    CHECK(config.body.starts_with("dl = "));
    const auto etag = std::ranges::find(config.headers, std::string{"ETag"}, &std::pair<std::string, std::string>::first);
    REQUIRE(etag != config.headers.end());
    const auto unchanged =
        reg.handle({.method = "GET", .target = "/config.toml", .headers = {{"if-none-match", etag->second}}, .body = {}});
    CHECK_EQ(unchanged.status, 304);
    CHECK_EQ(reg.handle({.method = "GET", .target = "/.cx-registry/tokens.toml", .headers = {}, .body = {}}).status,
             404);
    CHECK_EQ(reg.handle({.method = "GET", .target = "/../secret", .headers = {}, .body = {}}).status, 404);
    CHECK_EQ(reg.handle({.method = "DELETE", .target = "/x", .headers = {}, .body = {}}).status, 405);

    // A package to publish.
    const auto src = dir.path / "pkg";
    REQUIRE_OK(fs::write_file(src / "cx.toml", "[package]\nname = \"pkg\"\nversion = \"1.0.0\"\ndescription = \"d\"\n"
                                               "license = \"MIT\"\n"));
    REQUIRE_OK(fs::write_file(src / "include" / "pkg" / "pkg.hpp", "inline int pkg() { return 1; }\n"));
    auto manifest = load_manifest(src);
    REQUIRE_OK(manifest);
    auto archive = build_archive(*manifest, src / "target");
    REQUIRE_OK(archive);
    const auto url_of = [](const std::optional<std::string>&) -> Result<std::string> { return std::string{"x"}; };
    auto entry = make_index_entry(*manifest, archive->checksum, "x", url_of);
    REQUIRE_OK(entry);
    const auto body = upload_body(serialize_index_version(*entry), archive->bytes);
    const std::string target = "/api/v1/packages/pkg/1.0.0";

    CHECK_EQ(reg.handle(put(target, "", body)).status, 401);
    CHECK_EQ(reg.handle(put(target, "wrong", body)).status, 401);
    CHECK_EQ(reg.handle(put(target, yanker, body)).status, 403); // no publish scope
    CHECK_EQ(reg.handle(put("/api/v1/packages/other/1.0.0", publisher, body)).status, 403); // not `pk*`
    CHECK_EQ(reg.handle(put("/api/v1/packages/pkg/2.0.0", publisher, body)).status, 400); // version mismatch
    CHECK_EQ(reg.handle(put(target, publisher, "short")).status, 400);
    auto tampered = archive->bytes;
    tampered.back() = static_cast<char>(tampered.back() ^ 1);
    CHECK_EQ(reg.handle(put(target, publisher, upload_body(serialize_index_version(*entry), tampered))).status, 400);
    auto lying = *entry;
    lying.dependencies.push_back({.name = "evil", .requirement = "^1"});
    const auto lie = reg.handle(put(target, publisher, upload_body(serialize_index_version(lying), archive->bytes)));
    CHECK_EQ(lie.status, 400);
    CHECK(lie.body.find("doesn't match the package's cx.toml") != std::string::npos);
    CHECK(!fs::exists(root / "3" / "p" / "pkg"));

    const auto published = reg.handle(put(target, publisher, body));
    CHECK_EQ(published.status, 201);
    CHECK(fs::exists(root / "archives" / "pkg-1.0.0.tar.gz"));
    const auto index_text = fs::read_file(root / "3" / "p" / "pkg");
    REQUIRE_OK(index_text);
    CHECK(index_text->find("version = \"1.0.0\"") != std::string::npos);
    CHECK_EQ(reg.handle(put(target, publisher, body)).status, 409);
    CHECK(!fs::exists(root / ".cx-registry" / "tmp" / "pkg-1.0.0")); // cleaned up

    CHECK_EQ(reg.handle(put(target + "/yank", publisher)).status, 403);
    CHECK_EQ(reg.handle(put(target + "/yank", yanker)).status, 200);
    CHECK(fs::read_file(root / "3" / "p" / "pkg")->find("yanked = true") != std::string::npos);
    CHECK_EQ(reg.handle(put(target + "/unyank", yanker)).status, 200);
    CHECK(fs::read_file(root / "3" / "p" / "pkg")->find("yanked = true") == std::string::npos);
    CHECK_EQ(reg.handle(put("/api/v1/packages/pkg/9.0.0/yank", yanker)).status, 404);

    // Search (roadmap 31): the API and the static search.toml agree.
    const auto search = [&](std::string query) {
        return reg.handle(
            {.method = "GET", .target = "/api/v1/search", .query = std::move(query), .headers = {}, .body = {}});
    };
    const auto found = search("q=pk&limit=5");
    CHECK_EQ(found.status, 200);
    auto entries = parse_search_file(found.body, "search");
    REQUIRE_OK(entries);
    CHECK(*entries == (std::vector<SearchEntry>{{.name = "pkg", .version = "1.0.0", .description = "d"}}));
    entries = parse_search_file(search("q=nothing").body, "search");
    REQUIRE_OK(entries);
    CHECK(entries->empty());
    CHECK_EQ(search("q=pk&limit=x").status, 400);
    const auto file = fs::read_file(root / "search.toml");
    REQUIRE_OK(file);
    CHECK(file->find("name = \"pkg\"") != std::string::npos);
    // Yanking the only version takes the package out of the list.
    CHECK_EQ(reg.handle(put(target + "/yank", yanker)).status, 200);
    entries = parse_search_file(search("q=pkg").body, "search");
    REQUIRE_OK(entries);
    CHECK(entries->empty());
    CHECK(fs::read_file(root / "search.toml")->find("pkg") == std::string::npos);
}

TEST_CASE("server: query strings") {
    const auto head = server::parse_head("GET /api/v1/search?q=a%2Bb+c&limit=3 HTTP/1.1\r\nHost: x\r\n");
    REQUIRE_OK(head);
    CHECK_EQ(head->target, "/api/v1/search");
    CHECK_EQ(head->query, "q=a%2Bb+c&limit=3");
    CHECK_EQ(server::query_param(head->query, "q"), std::optional<std::string>{"a+b c"});
    CHECK_EQ(server::query_param(head->query, "limit"), std::optional<std::string>{"3"});
    CHECK(!server::query_param(head->query, "x").has_value());
    CHECK_EQ(server::query_param("q=%zz%4", "q"), std::optional<std::string>{"%zz%4"}); // not escapes: kept
}

TEST_CASE("server: signing changed index files") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    REQUIRE_OK(fs::write_file(root / "3" / "p" / "pkg", "[[version]]\nversion = \"1.0.0\"\nchecksum = \"sha256:00\"\n"));
    const auto key = signing::generate();
    REQUIRE_OK(fs::write_file(root / ".cx-registry" / "tokens.toml",
                              server::format_tokens({{.name = "y", .sha256 = sha256_hex("t"), .scopes = {"yank"}}})));
    auto reg = server::Registry::open({.root = root, .tokens_file = {}, .signing_key = key});
    REQUIRE_OK(reg);
    CHECK_EQ(reg->handle(put("/api/v1/packages/pkg/1.0.0/yank", "t")).status, 200);
    const auto text = fs::read_file(root / "3" / "p" / "pkg");
    const auto sig = fs::read_file(root / "3" / "p" / "pkg.sig");
    REQUIRE_OK(text);
    REQUIRE_OK(sig);
    CHECK_OK(signing::verify(*text, *sig, {signing::public_key(key)}, "pkg"));
    // The search list changed with it, and is signed too.
    const auto search = fs::read_file(root / "search.toml");
    const auto search_sig = fs::read_file(root / "search.toml.sig");
    REQUIRE_OK(search);
    REQUIRE_OK(search_sig);
    CHECK_OK(signing::verify(*search, *search_sig, {signing::public_key(key)}, "search.toml"));
}
