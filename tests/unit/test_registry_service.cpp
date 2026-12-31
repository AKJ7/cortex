/**
 * @file test_registry_service.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx-registry` as a service: concurrent uploads, storage, quotas, download counts and pages.
 */
#include "test.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/owners.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/quota.hpp"
#include "cx/registry/server.hpp"
#include "cx/registry/storage.hpp"
#include "cx/registry/web.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace cx;
using namespace cx::registry;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-service-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// Files in memory: what a store that isn't a directory looks like to the server.
class MemoryStorage final : public Storage {
public:
    [[nodiscard]] Result<std::optional<std::string>> read(const std::string& key) const override {
        const std::scoped_lock guard{lock_};
        const auto it = files_.find(key);
        return it == files_.end() ? std::nullopt : std::optional{it->second};
    }
    Result<void> write(const std::string& key, std::string_view bytes) override {
        const std::scoped_lock guard{lock_};
        files_.insert_or_assign(key, std::string{bytes});
        return {};
    }
    [[nodiscard]] Result<std::optional<std::uint64_t>> size(const std::string& key) const override {
        const std::scoped_lock guard{lock_};
        const auto it = files_.find(key);
        return it == files_.end() ? std::nullopt : std::optional<std::uint64_t>{it->second.size()};
    }
    [[nodiscard]] Result<std::vector<std::string>> list() const override {
        const std::scoped_lock guard{lock_};
        std::vector<std::string> out;
        for (const auto& [key, _] : files_) {
            out.push_back(key);
        }
        return out;
    }

private:
    mutable std::mutex lock_;
    std::map<std::string, std::string> files_ = {};
};

/// A registry directory with the tokens `alice` and `bob` (users) and `ops` (nobody's).
Result<void> make_registry(const std::filesystem::path& root) {
    const auto token = [](std::string name, std::optional<std::string> user) {
        return server::Token{.name = name,
                             .sha256 = sha256_hex(name + "-secret"),
                             .scopes = {"publish", "yank"},
                             .user = std::move(user)};
    };
    return fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n")
        .and_then([&] {
            return fs::write_file(root / ".cx-registry" / "users.toml",
                                  owners::format_users({.users = {"alice", "bob"}, .teams = {}}));
        })
        .and_then([&] {
            return fs::write_file(
                root / ".cx-registry" / "tokens.toml",
                server::format_tokens({token("alice", "alice"), token("bob", "bob"), token("ops", std::nullopt)}));
        });
}

void put_le32(std::string& out, std::size_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        out += static_cast<char>((value >> (8 * i)) & 0xFFU);
    }
}

/// The request that publishes a small package; `files` are added to it.
Result<server::HttpRequest> upload(const std::filesystem::path& work, const std::string& name,
                                   const std::string& version, const std::string& who,
                                   const std::map<std::string, std::string>& files = {}) {
    const auto src = work / std::format("{}-{}-{}", name, version, who);
    auto written = fs::write_file(src / "cx.toml", std::format("[package]\nname = \"{}\"\nversion = \"{}\"\n"
                                                               "description = \"d\"\nlicense = \"MIT\"\n",
                                                               name, version))
                       .and_then([&] { return fs::write_file(src / "src" / "a.cpp", "int a() { return 1 < 2; }\n"); });
    for (const auto& [file, content] : files) {
        written = std::move(written).and_then([&] { return fs::write_file(src / file, content); });
    }
    return std::move(written).and_then([&] { return load_manifest(src); }).and_then([&](const Manifest& m) {
        return build_archive(m, src / "target").and_then([&](const PackageArchive& archive) {
            const auto url = [](const std::optional<std::string>&) { return Result<std::string>{"x"}; };
            return make_index_entry(m, archive.checksum, "x", url).transform([&](const IndexVersion& entry) {
                const auto text = serialize_index_version(entry);
                std::string body;
                put_le32(body, text.size());
                body += text;
                put_le32(body, archive.bytes.size());
                body += archive.bytes;
                return server::HttpRequest{.method = "PUT",
                                           .target = std::format("/api/v1/packages/{}/{}", name, version),
                                           .headers = {{"authorization", std::format("Bearer {}-secret", who)}},
                                           .body = std::move(body)};
            });
        });
    });
}

server::HttpRequest get(std::string target) {
    return {.method = "GET", .target = std::move(target), .headers = {}, .body = {}};
}

std::string header(const server::HttpResponse& response, const std::string& name) {
    const auto it = std::ranges::find(response.headers, name, &std::pair<std::string, std::string>::first);
    return it == response.headers.end() ? std::string{} : it->second;
}

} // namespace

TEST_CASE("registry service: a local storage") {
    TempDir dir;
    LocalStorage storage{dir.path};
    const auto missing = storage.read("fm/t/fmt");
    REQUIRE_OK(missing);
    CHECK(!missing->has_value());
    CHECK(storage.size("fm/t/fmt").value_or(9) == std::optional<std::uint64_t>{});
    REQUIRE_OK(storage.write("fm/t/fmt", "abc"));
    REQUIRE_OK(storage.write("config.toml", ""));
    REQUIRE_OK(storage.write(".cx-registry/tokens.toml", "secret"));
    CHECK_EQ(storage.read("fm/t/fmt")->value_or(""), std::string{"abc"});
    CHECK(storage.size("fm/t/fmt").value_or(9) == std::optional<std::uint64_t>{3});
    const auto keys = storage.list();
    REQUIRE_OK(keys);
    CHECK_EQ(*keys, (std::vector<std::string>{"config.toml", "fm/t/fmt"})); // never the server's own files
}

TEST_CASE("registry service: parallel uploads of different packages") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(make_registry(root));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    constexpr std::size_t kUploads = 12;
    std::vector<server::HttpRequest> requests;
    for (std::size_t i = 0; i < kUploads; ++i) {
        auto request = upload(dir.path / "src", std::format("pkg{}", i), "1.0.0", i % 2 == 0 ? "alice" : "bob");
        REQUIRE_OK(request);
        requests.push_back(std::move(*request));
    }
    std::vector<int> statuses(kUploads);
    std::atomic<bool> done = false;
    std::atomic<int> bad_reads = 0;
    std::thread reader{[&] {
        while (!done) {
            // What is served is always a whole file.
            const auto list = opened->handle(get("/search.toml"));
            if (list.status == 200 && !parse_search_file(list.body, "search.toml")) {
                ++bad_reads;
            }
            if (opened->handle(get("/")).status != 200) {
                ++bad_reads;
            }
        }
    }};
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < kUploads; ++i) {
        threads.emplace_back([&, i] { statuses[i] = opened->handle(requests[i]).status; });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    done = true;
    reader.join();
    CHECK_EQ(bad_reads.load(), 0);
    CHECK_EQ(statuses, std::vector<int>(kUploads, 201));

    // Nothing got lost: every package, its owner, its line in the search list and its log entry.
    const auto packages = collect_packages(root);
    REQUIRE_OK(packages);
    CHECK_EQ(packages->size(), kUploads);
    const auto list = fs::read_file(root / "search.toml").and_then([](const std::string& text) {
        return parse_search_file(text, "search.toml");
    });
    REQUIRE_OK(list);
    CHECK_EQ(list->size(), kUploads);
    const auto owned = fs::read_file(root / ".cx-registry" / "owners.toml").and_then([](const std::string& text) {
        return owners::parse_owners(text, "owners.toml");
    });
    REQUIRE_OK(owned);
    CHECK_EQ(owned->size(), kUploads);
    const auto events = fs::read_file(root / ".cx-registry" / "log.toml").and_then([](const std::string& text) {
        return owners::parse_log(text, "log.toml");
    });
    REQUIRE_OK(events);
    REQUIRE(events->size() == kUploads);
    CHECK(events->front().size.value_or(0) > 0);
    CHECK(events->front().time > 0);
}

TEST_CASE("registry service: the same version uploaded several times at once is published once") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(make_registry(root));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    std::vector<server::HttpRequest> requests;
    for (const auto* who : {"alice", "bob", "alice", "bob", "ops", "alice"}) {
        auto request = upload(dir.path / "src", "pkg", "1.0.0", who);
        REQUIRE_OK(request);
        requests.push_back(std::move(*request));
    }
    std::vector<int> statuses(requests.size());
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        threads.emplace_back([&, i] { statuses[i] = opened->handle(requests[i]).status; });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK_EQ(std::ranges::count(statuses, 201), 1);
    // The others find it published, or owned by the user who was first.
    CHECK(std::ranges::all_of(statuses, [](int s) { return s == 201 || s == 409 || s == 403; }));
    const auto packages = collect_packages(root);
    REQUIRE_OK(packages);
    REQUIRE(packages->size() == 1u);
    CHECK_EQ(packages->front().versions.size(), 1u);
}

TEST_CASE("registry service: a storage that isn't a directory") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(make_registry(root));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}}, std::make_unique<MemoryStorage>());
    REQUIRE_OK(opened);
    const auto request = upload(dir.path / "src", "pkg", "1.0.0", "alice");
    REQUIRE_OK(request);
    CHECK_EQ(opened->handle(*request).status, 201);
    CHECK(!fs::exists(root / "3"));
    CHECK(!fs::exists(root / "archives"));
    CHECK(opened->handle(get("/3/p/pkg")).body.contains("version = \"1.0.0\""));
    CHECK_EQ(opened->handle(get("/archives/pkg-1.0.0.tar.gz")).status, 200);
    auto yank = *request;
    yank.target += "/yank";
    CHECK_EQ(opened->handle(yank).status, 200);
    CHECK(opened->handle(get("/3/p/pkg")).body.contains("yanked = true"));
}

TEST_CASE("registry service: quotas and upload rates") {
    const std::vector<owners::Event> events{
        {.action = "publish",
         .package = "a",
         .detail = "1.0.0",
         .user = "alice",
         .token = "t",
         .size = 600,
         .time = 100},
        {.action = "publish", .package = "b", .detail = "1.0.0", .user = "alice", .token = "t", .time = 5000},
        {.action = "yank", .package = "b", .detail = "1.0.0", .user = "alice", .token = "t", .time = 5000},
        {.action = "publish",
         .package = "c",
         .detail = "1.0.0",
         .user = "",
         .token = "ops",
         .size = 9000,
         .time = 5000}};
    Quota quota{{.storage = 1000, .uploads_per_hour = 2}, events, [](const owners::Event&) { return 300U; }};
    CHECK_EQ(Quota::publisher("alice", "laptop"), std::optional<std::string>{"alice"});
    CHECK_EQ(Quota::publisher("", "ops"), std::optional<std::string>{}); // the administrator's
    CHECK(Quota::publisher("", "trusted publishing: github:o/r release.yml").has_value());
    // 900 of 1000 are used, 300 of them by an event from before sizes were logged.
    CHECK_OK(quota.check_storage("alice", 100));
    CHECK_ERR(quota.check_storage("alice", 101));
    CHECK_OK(quota.check_storage("bob", 1000));
    quota.add_storage("bob", 1000);
    CHECK_ERR(quota.check_storage("bob", 1));
    // One upload counts from the log, the other one is more than an hour old.
    CHECK(!quota.try_upload("alice", 5100));
    CHECK_EQ(quota.try_upload("alice", 5200), std::optional<std::int64_t>{3400});
    CHECK(!quota.try_upload("bob", 5200));
    CHECK(!quota.try_upload("alice", 8600));

    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(make_registry(root));
    const auto open = [&](QuotaLimits limits) {
        return server::Registry::open({.root = root, .tokens_file = {}, .limits = limits});
    };
    const auto first = upload(dir.path / "src", "one", "1.0.0", "alice");
    const auto second = upload(dir.path / "src", "two", "1.0.0", "alice");
    const auto others = upload(dir.path / "src", "three", "1.0.0", "ops");
    REQUIRE_OK(first);
    REQUIRE_OK(second);
    REQUIRE_OK(others);
    {
        auto tiny = open({.storage = 10});
        REQUIRE_OK(tiny);
        const auto refused = tiny->handle(*first);
        CHECK_EQ(refused.status, 403);
        CHECK(refused.body.contains("`alice` has 0.0 MiB of 0.0 MiB left"));
        CHECK(!fs::exists(root / "archives"));
        CHECK_EQ(tiny->handle(*others).status, 201);
    }
    {
        auto slow = open({.uploads_per_hour = 1});
        REQUIRE_OK(slow);
        CHECK_EQ(slow->handle(*first).status, 201);
        const auto refused = slow->handle(*second);
        CHECK_EQ(refused.status, 429);
        CHECK(!header(refused, "Retry-After").empty());
    }
    // The log remembers across a restart.
    auto again = open({.uploads_per_hour = 1});
    REQUIRE_OK(again);
    CHECK_EQ(again->handle(*second).status, 429);
}

TEST_CASE("registry service: download counts") {
    const DownloadCounts counts{{"acme/zlib", {{"1.0.0", 2}}}, {"fmt", {{"11.0.0", 7}, {"9.1.0", 1}}}};
    const auto parsed = parse_downloads(format_downloads(counts), "downloads.toml");
    REQUIRE_OK(parsed);
    CHECK(*parsed == counts);
    CHECK_ERR(parse_downloads("[fmt]\n\"1.0.0\" = -1\n", "d"));
    CHECK_ERR(parse_downloads("fmt = 1\n", "d"));

    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(make_registry(root));
    {
        auto opened = server::Registry::open({.root = root, .tokens_file = {}});
        REQUIRE_OK(opened);
        const auto request = upload(dir.path / "src", "pkg", "1.0.0", "alice");
        REQUIRE_OK(request);
        REQUIRE(opened->handle(*request).status == 201);
        const auto archive = opened->handle(get("/archives/pkg-1.0.0.tar.gz"));
        CHECK_EQ(archive.status, 200);
        // Neither a check for changes, nor the headers alone, nor another file is a download.
        auto unchanged = get("/archives/pkg-1.0.0.tar.gz");
        unchanged.headers.emplace("if-none-match", header(archive, "ETag"));
        CHECK_EQ(opened->handle(unchanged).status, 304);
        auto head = get("/archives/pkg-1.0.0.tar.gz");
        head.method = "HEAD";
        CHECK_EQ(opened->handle(head).status, 200);
        CHECK_EQ(opened->handle(get("/config.toml")).status, 200);
    }
    const auto written = fs::read_file(root / ".cx-registry" / "downloads.toml");
    REQUIRE_OK(written);
    CHECK(written->contains("[pkg]\n\"1.0.0\" = 1\n"));
    auto again = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(again);
    CHECK(again->handle(get("/packages/pkg/")).body.contains("<h3>Downloads</h3>\n<p>1</p>"));
}

TEST_CASE("registry service: pages and the source viewer") {
    CHECK_EQ(decode_path_part("a%20b.txt"), std::optional<std::string>{"a b.txt"});
    for (const auto* bad : {"..", "%2e%2e", "a%2Fb", "a%5cb", "%", "%zz", "%00", "", "C%3A"}) {
        CHECK(!decode_path_part(bad));
    }

    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(make_registry(root));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    CHECK_EQ(opened->handle(get("/packages/pkg/")).status, 404);
    const auto request = upload(dir.path / "src", "pkg", "1.0.0", "alice",
                                {{"README.md", "# Hi <script>alert(1)</script>\n"},
                                 {"include/pkg/a & b.txt", "x"},
                                 {"include/pkg/data.bin", std::string{"\0\1", 2}}});
    REQUIRE_OK(request);
    REQUIRE(opened->handle(*request).status == 201);

    const auto home = opened->handle(get("/"));
    CHECK_EQ(home.status, 200);
    CHECK(home.body.contains("packages/pkg/"));
    CHECK(header(home, "Content-Type").starts_with("text/html"));
    CHECK(header(home, "Content-Security-Policy").contains("default-src 'none'"));
    CHECK_EQ(header(home, "X-Content-Type-Options"), std::string{"nosniff"});
    const auto redirect = opened->handle(get("/packages/pkg"));
    CHECK_EQ(redirect.status, 301);
    CHECK_EQ(header(redirect, "Location"), std::string{"pkg/"});
    const auto page = opened->handle(get("/packages/pkg/"));
    CHECK_EQ(page.status, 200);
    CHECK(page.body.contains("../../source/pkg/1.0.0/"));
    CHECK(page.body.contains("# Hi &lt;script&gt;"));
    CHECK(!page.body.contains("alert(1)</script>"));
    for (const auto* file : {"/style.css", "/index.json", "/feed.xml"}) {
        CHECK_EQ(opened->handle(get(file)).status, 200);
    }

    const auto top = opened->handle(get("/source/pkg/1.0.0/"));
    CHECK_EQ(top.status, 200);
    CHECK(top.body.contains("<a href=\"src/\">src/</a>"));
    CHECK(top.body.contains("<a href=\"cx.toml\">cx.toml</a>"));
    CHECK(top.body.contains("href=\"../../../style.css\""));
    CHECK_EQ(header(opened->handle(get("/source/pkg/1.0.0")), "Location"), std::string{"1.0.0/"});
    CHECK(opened->handle(get("/source/pkg/1.0.0/src/a.cpp")).body.contains("return 1 &lt; 2;"));
    CHECK(
        opened->handle(get("/source/pkg/1.0.0/include/pkg/")).body.contains("href=\"a%20%26%20b.txt\">a &amp; b.txt"));
    CHECK_EQ(opened->handle(get("/source/pkg/1.0.0/include/pkg/a%20%26%20b.txt")).status, 200);
    CHECK(opened->handle(get("/source/pkg/1.0.0/include/pkg/data.bin")).body.contains("2 bytes, not shown"));
    for (const auto* missing : {"/source/pkg/2.0.0/", "/source/other/1.0.0/", "/source/pkg/1.0.0/no.txt",
                                "/source/pkg/1.0.0/%2e%2e/%2e%2e/tokens.toml", "/source/pkg/1.0.0/../../tokens.toml",
                                "/.cx-registry/tokens.toml", "/packages/"}) {
        CHECK_EQ(opened->handle(get(missing)).status, 404);
    }
}
