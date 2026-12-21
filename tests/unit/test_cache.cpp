#include "test.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <random>

using namespace cx;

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

cache::Entry entry(cache::Kind kind, std::string key, std::uintmax_t size, std::int64_t last_use) {
    return {.kind = kind, .path = std::filesystem::path{key}, .key = std::move(key), .size = size, .last_use = last_use};
}

std::vector<std::string> keys(const std::vector<const cache::Entry*>& chosen) {
    std::vector<std::string> out;
    for (const auto* e : chosen) {
        out.push_back(e->key);
    }
    return out;
}

} // namespace

TEST_CASE("cache: ages and sizes") {
    CHECK_EQ(*cache::parse_age("90d"), 90 * 86400);
    CHECK_EQ(*cache::parse_age("12h"), 12 * 3600);
    CHECK_EQ(*cache::parse_age("2w"), 14 * 86400);
    CHECK_EQ(*cache::parse_age("30s"), 30);
    CHECK_ERR(cache::parse_age("90"));
    CHECK_ERR(cache::parse_age("d"));
    CHECK_ERR(cache::parse_age("5y"));
    CHECK_EQ(*cache::parse_size("10GiB"), 10ULL << 30U);
    CHECK_EQ(*cache::parse_size("500MB"), 500000000ULL);
    CHECK_EQ(*cache::parse_size("1g"), 1ULL << 30U);
    CHECK_EQ(*cache::parse_size("4096"), 4096ULL);
    CHECK_ERR(cache::parse_size("10 parsecs"));
    CHECK_EQ(cache::format_size(512), "512 B");
    CHECK_EQ(cache::format_size(1536), "1.5 KiB");
    CHECK_EQ(cache::format_size(3ULL << 30U), "3.0 GiB");
    CHECK_OK(cache::parse_kind("artifacts"));
    CHECK_ERR(cache::parse_kind("everything"));
}

TEST_CASE("cache: choosing what gc removes") {
    constexpr std::int64_t day = 86400;
    const std::int64_t now = 1000 * day;
    std::vector<cache::Entry> entries{
        entry(cache::Kind::Registry, "registry/abc/src/fmt-11.0.0", 100, now - 200 * day),
        entry(cache::Kind::Registry, "registry/abc/archives/fmt-11.0.0.tar.gz", 50, now - 200 * day),
        entry(cache::Kind::Registry, "registry/abc/src/old-1.0.0", 100, now - 200 * day),
        entry(cache::Kind::Registry, "registry/abc/src/new-1.0.0", 100, now - 1 * day),
        entry(cache::Kind::Index, "registry/abc/index", 10, now - 500 * day),
        entry(cache::Kind::Git, "git/checkouts/dep-0123456789ab/aaaaaaaaaaaa", 30, now - 300 * day),
        entry(cache::Kind::Artifacts, "artifacts/x-1", 400, now - 10 * day),
        entry(cache::Kind::Artifacts, "artifacts/y-1", 300, now - 20 * day),
        entry(cache::Kind::Tools, "tools/ninja-1.11.0-linux-x86_64", 5, now),
    };
    entries.back().superseded = true;
    // Registry fmt and the git checkout are locked by the project.
    Lockfile lock;
    lock.packages.push_back({.name = "fmt", .version = "11.0.0", .source = "registry+https://r"});
    lock.packages.push_back(
        {.name = "dep", .version = "1.0.0", .source = "git+https://g/dep?tag=v1", .commit = std::string(40, 'a')});
    auto keep = cache::keep_for(lock);
    // keep_for computes the repository key itself; point the test entry at it.
    const auto git_key = *std::ranges::find_if(keep.git, [](const std::string& k) { return k.starts_with("checkouts/"); });
    entries[5].key = "git/" + git_key;

    const auto by_age = cache::select(entries, {.max_age = 90 * day, .now = now}, keep);
    CHECK_EQ(keys(by_age),
             (std::vector<std::string>{"registry/abc/src/old-1.0.0", "tools/ninja-1.11.0-linux-x86_64"}));

    // Without options: 90 days. The index is only removed when asked for.
    CHECK_EQ(cache::select(entries, {.now = now}, keep).size(), 2u);
    const auto index = cache::select(entries, {.kinds = {cache::Kind::Index}, .now = now}, keep);
    CHECK_EQ(keys(index), std::vector<std::string>{"registry/abc/index"});

    // A size limit removes the least recently used until the rest fits.
    const auto by_size =
        cache::select(entries, {.max_size = 500, .kinds = {cache::Kind::Artifacts}, .now = now}, keep);
    CHECK_EQ(keys(by_size), std::vector<std::string>{"artifacts/y-1"});
    const auto none = cache::select(entries, {.max_size = 10000, .kinds = {cache::Kind::Artifacts}, .now = now}, keep);
    CHECK(none.empty());
}

TEST_CASE("cache: recorded uses and scanning") {
    TempDir dir;
    const auto root = dir.path / "home";
#ifdef _WIN32
    _putenv_s("CX_HOME", root.string().c_str());
#else
    ::setenv("CX_HOME", root.string().c_str(), 1);
#endif
    REQUIRE_OK(fs::write_file(root / "registry" / "abc" / "src" / "a-1.0.0" / "cx.toml", "x"));
    REQUIRE_OK(fs::write_file(root / "registry" / "abc" / "index" / "1" / "a", "[[version]]\n"));
    REQUIRE_OK(fs::write_file(root / "artifacts" / "a-key" / "cx-artifact.ok", ""));
    REQUIRE_OK(fs::write_file(root / "tools" / "cmake-old" / "bin" / "cmake", "12345"));
    cache::touch(root / "registry" / "abc" / "src" / "a-1.0.0");
    REQUIRE_OK(cache::flush());
    const auto recorded = fs::read_file(root / "last-use.toml");
    REQUIRE_OK(recorded);
    CHECK(recorded->find("\"registry/abc/src/a-1.0.0\" = ") != std::string::npos);

    const auto entries = cache::scan(root, {});
    REQUIRE_OK(entries);
    REQUIRE(entries->size() == 4u);
    CHECK_EQ((*entries)[0].key, "artifacts/a-key");
    CHECK((*entries)[1].kind == cache::Kind::Index); // keys sort "index" before "src"
    CHECK((*entries)[2].kind == cache::Kind::Registry);
    CHECK((*entries)[3].superseded); // not a pinned tool directory
    CHECK_EQ((*entries)[3].size, 5u);
    const auto chosen = cache::select(*entries, {.kinds = {cache::Kind::Tools}, .now = cache::now()}, {});
    REQUIRE_OK(cache::remove_entries(chosen));
    CHECK(!fs::exists(root / "tools" / "cmake-old"));
#ifdef _WIN32
    _putenv_s("CX_HOME", "");
#else
    ::unsetenv("CX_HOME");
#endif
}

#if __cpp_lib_chrono >= 201907L // utc_clock; libc++ (macOS) has none
namespace {

/// A clock like MSVC's file_clock: to_utc() but no to_sys().
struct UtcOnlyClock {
    using duration = std::chrono::seconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<UtcOnlyClock>;
    static std::chrono::utc_seconds to_utc(time_point t) {
        return std::chrono::utc_clock::from_sys(std::chrono::sys_seconds{t.time_since_epoch()});
    }
};

} // namespace
#endif

TEST_CASE("fs: the empty parent of a bare file name needs no directory") {
    CHECK_OK(fs::create_directories(std::filesystem::path{"release.key"}.parent_path()));
}

TEST_CASE("fs: file times in Unix seconds, with to_sys() or only to_utc()") {
    // 2023-11-14T22:13:20Z, after many leap seconds: to_utc and back must cancel out.
    constexpr std::int64_t kWhen = 1'700'000'000;
#if __cpp_lib_chrono >= 201907L
    CHECK_EQ(fs::unix_seconds<UtcOnlyClock>(UtcOnlyClock::time_point{std::chrono::seconds{kWhen}}), kWhen);
#endif
    // The real file_clock: a file written now has about the current time.
    const auto file = std::filesystem::temp_directory_path() / std::format("cx-test-mtime-{}", kWhen);
    REQUIRE_OK(fs::write_file(file, "x"));
    std::error_code ec;
    const auto written = fs::unix_seconds(std::filesystem::last_write_time(file, ec));
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    CHECK(!ec);
    CHECK(written > now - 600 && written < now + 600);
    (void)fs::remove_file(file);
}
