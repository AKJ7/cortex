/**
 * @file test_exclude_newer.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of resolving as of a date: times, durations, `published`, `exclude-newer` and `cooldown`.
 */
#include "test.hpp"

#include "cx/commands/discover.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/index.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <system_error>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/** Sets an environment variable for the lifetime of the object, restoring it afterwards. */
class ScopedEnv {
public:
    ScopedEnv(std::string name, const std::string& value) : name_(std::move(name)) {
        if (const char* old = std::getenv(name_.c_str())) {
            old_ = old;
        }
        set(value.c_str());
    }
    ~ScopedEnv() { set(old_ ? old_->c_str() : nullptr); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    void set(const char* value) {
#ifdef _WIN32
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            ::setenv(name_.c_str(), value, 1);
        } else {
            ::unsetenv(name_.c_str());
        }
#endif
    }

    std::string name_;
    std::optional<std::string> old_;
};

constexpr std::int64_t kDay = 86400;

/** 2026-12-01T00:00:00Z. */
std::int64_t december() { return *time::parse_rfc3339("2026-12-01"); }

/** A local registry with `fmt` 1.0.0 (published Nov 1), 1.1.0 (Nov 25), 1.2.0 (Nov 30) and 1.3.0 (no date). */
struct Registry {
    TempDir dir;
    ScopedEnv url{"CX_REGISTRY", dir.path.string()};

    explicit Registry(bool undated = false) {
        std::string text;
        for (const auto& [version, date] :
             {std::pair{"1.0.0", "2026-11-01T00:00:00Z"}, std::pair{"1.1.0", "2026-11-25T00:00:00Z"},
              std::pair{"1.2.0", "2026-11-30T00:00:00Z"}}) {
            text += std::format("[[version]]\nversion = \"{}\"\nchecksum = \"sha256:00\"\npublished = \"{}\"\n\n",
                                version, date);
        }
        if (undated) {
            text += "[[version]]\nversion = \"1.3.0\"\nchecksum = \"sha256:00\"\n";
        }
        (void)fs::write_file(dir.path / registry::index_path("fmt"), text);
        (void)fs::write_file(dir.path / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n");
    }
};

/** A root package in `dir` that depends on `fmt = "^1"`, with `resolver` as its `[resolver]` table. */
Result<Manifest> root(const TempDir& dir, std::string_view resolver = "") {
    return fs::write_file(dir.path / "cx.toml",
                          std::format("[package]\nname = \"app\"\nversion = \"0.1.0\"\n\n[dependencies]\nfmt = "
                                      "\"^1\"\n\n[resolver]\n{}\n",
                                      resolver))
        .and_then([&] { return load_manifest(dir.path); });
}

/** The version of `fmt` a resolution picks, or the error. */
std::string chosen(const Manifest& manifest, const ResolveOptions& options) {
    const auto versions = solve_versions(manifest, options);
    if (!versions) {
        return "error: " + versions.error().message();
    }
    const auto it = versions->find("fmt");
    return it == versions->end() ? "no fmt" : it->second.to_string();
}

} // namespace

TEST_CASE("time: RFC 3339 times and plain dates") {
    CHECK_EQ(*time::parse_rfc3339("1970-01-01T00:00:00Z"), 0);
    CHECK_EQ(*time::parse_rfc3339("2026-11-30"), 1795996800);
    CHECK_EQ(*time::parse_rfc3339("2026-11-30T12:00:00Z"), 1795996800 + 12 * 3600);
    CHECK_EQ(*time::parse_rfc3339("2026-11-30t12:00:00.123456z"), 1795996800 + 12 * 3600);
    CHECK_EQ(*time::parse_rfc3339("2026-11-30 14:00:00+02:00"), 1795996800 + 12 * 3600);
    CHECK_EQ(*time::parse_rfc3339("2026-11-30T10:30:00-01:30"), 1795996800 + 12 * 3600);
    CHECK_EQ(*time::parse_rfc3339("2024-02-29"), *time::parse_rfc3339("2024-02-28") + kDay);
    for (const auto* bad : {"", "2026-11", "2026-13-01", "2026-02-30", "2025-02-29", "2026-11-30T12:00",
                            "2026-11-30T12:00:00", "2026-11-30T24:00:00Z", "2026-11-30T12:00:00.Z",
                            "2026-11-30T12:00:00+0200", "26-11-30", "2026-11-30Z", "yesterday"}) {
        CHECK_ERR(time::parse_rfc3339(bad));
    }
    CHECK(time::parse_rfc3339("now").error().message().contains("RFC 3339"));
    for (const std::int64_t t : {std::int64_t{0}, std::int64_t{1795996800}, std::int64_t{951782400 + 12345},
                                 std::int64_t{-86401}, std::int64_t{4102444799}}) {
        CHECK_EQ(*time::parse_rfc3339(time::format_rfc3339(t)), t);
    }
    CHECK_EQ(time::format_rfc3339(1795996800 + 3661), "2026-11-30T01:01:01Z");
}

TEST_CASE("time: durations and now") {
    CHECK_EQ(*time::parse_duration("7d"), 7 * kDay);
    CHECK_EQ(*time::parse_duration("12h"), 12 * 3600);
    CHECK_EQ(*time::parse_duration("2w"), 14 * kDay);
    CHECK_EQ(*time::parse_duration("30m"), 1800);
    CHECK_EQ(*time::parse_duration("45s"), 45);
    CHECK_EQ(*time::parse_duration("0"), 0);
    for (const auto* bad : {"", "7", "d", "-1d", "7 d", "7days", "1.5d"}) {
        CHECK_ERR(time::parse_duration(bad));
    }
    {
        ScopedEnv epoch{"SOURCE_DATE_EPOCH", "1795996800"};
        CHECK_EQ(time::now(), 1795996800);
    }
    {
        ScopedEnv epoch{"SOURCE_DATE_EPOCH", "soon"};
        CHECK(time::now() > 1700000000);
    }
}

TEST_CASE("exclude-newer: the index's `published` and the manifest's settings") {
    const auto parsed = registry::parse_index_file(
        "[[version]]\nversion = \"1.0.0\"\nchecksum = \"sha256:00\"\npublished = \"2026-11-30T14:00:00+02:00\"\n", "x",
        "test");
    REQUIRE_OK(parsed);
    REQUIRE(parsed->size() == 1);
    CHECK_EQ(parsed->front().published, std::optional<std::int64_t>{1795996800 + 12 * 3600});
    // Written back in UTC.
    CHECK(registry::serialize_index_version(parsed->front()).contains("published = \"2026-11-30T12:00:00Z\"\n"));
    const auto bad =
        registry::parse_index_file("[[version]]\nversion = \"1.0.0\"\npublished = \"last week\"\n", "x", "test");
    REQUIRE(!bad);
    CHECK(bad.error().message().contains("`x` 1.0.0: `published`"));

    TempDir dir;
    const auto manifest = root(dir, "exclude-newer = \"2026-11-01\"\ncooldown = \"7d\"\n");
    REQUIRE_OK(manifest);
    REQUIRE(manifest->resolver.exclude_newer.has_value());
    CHECK_EQ(manifest->resolver.exclude_newer->seconds, *time::parse_rfc3339("2026-11-01"));
    CHECK_EQ(manifest->resolver.exclude_newer->text, "2026-11-01");
    REQUIRE(manifest->resolver.cooldown.has_value());
    CHECK_EQ(manifest->resolver.cooldown->seconds, 7 * kDay);
    CHECK_EQ(needed_cx_version(*manifest).second, "resolver.exclude-newer");
    const auto wrong_time = root(dir, "exclude-newer = \"November\"\n");
    REQUIRE(!wrong_time);
    CHECK(wrong_time.error().message().contains("`resolver.exclude-newer`: invalid time `November`"));
    const auto wrong_duration = root(dir, "cooldown = \"a week\"\n");
    REQUIRE(!wrong_duration);
    CHECK(wrong_duration.error().message().contains("`resolver.cooldown`: invalid duration `a week`"));
}

TEST_CASE("exclude-newer: the date filter") {
    DateFilter filter{.exclude_newer = ResolverTime{.seconds = december(), .text = "2026-12-01"},
                      .cooldown = ResolverTime{.seconds = 7 * kDay, .text = "7d"},
                      .now = december() + 10 * kDay};
    CHECK(filter.active());
    CHECK(!filter.excludes(std::nullopt));
    CHECK(!filter.excludes(december() - kDay));
    CHECK_EQ(filter.excludes(december() + kDay),
             std::optional<std::string>{"published 2026-12-02T00:00:00Z, after `exclude-newer` 2026-12-01"});
    filter.exclude_newer.reset();
    CHECK(!filter.excludes(december() + 2 * kDay));
    CHECK_EQ(filter.excludes(december() + 4 * kDay),
             std::optional<std::string>{"published 2026-12-05T00:00:00Z, cooldown 7d"});
    // What cx.lock already has is never taken back by a cooldown.
    CHECK(!filter.excludes(december() + 4 * kDay, true));
    filter.cooldown = ResolverTime{.seconds = 0, .text = "0"};
    CHECK(!filter.active());
    CHECK(!filter.excludes(december() + 9 * kDay));
}

TEST_CASE("exclude-newer: resolving as of a date, and with a cooldown") {
    Registry registry;
    TempDir dir;
    auto plain = root(dir);
    REQUIRE_OK(plain);
    const ResolveOptions at_december{.now = december()};
    CHECK_EQ(chosen(*plain, at_december), std::string{"1.2.0"});

    // `exclude-newer` between two releases picks the older one.
    auto as_of = root(dir, "exclude-newer = \"2026-11-26\"\n");
    REQUIRE_OK(as_of);
    CHECK_EQ(chosen(*as_of, at_december), std::string{"1.1.0"});
    // The command line replaces the manifest's setting.
    auto earlier = at_december;
    earlier.exclude_newer = ResolverTime{.seconds = *time::parse_rfc3339("2026-11-02"), .text = "2026-11-02"};
    CHECK_EQ(chosen(*as_of, earlier), std::string{"1.0.0"});

    // A cooldown of 3 days on December 1st leaves out 1.2.0 (Nov 30); 7 days also 1.1.0 (Nov 25).
    auto cooling = root(dir, "cooldown = \"3d\"\n");
    REQUIRE_OK(cooling);
    CHECK_EQ(chosen(*cooling, at_december), std::string{"1.1.0"});
    auto week = at_december;
    week.cooldown = ResolverTime{.seconds = 7 * kDay, .text = "7d"};
    CHECK_EQ(chosen(*cooling, week), std::string{"1.0.0"});
    auto none = at_december;
    none.cooldown = ResolverTime{.seconds = 0, .text = "0"};
    CHECK_EQ(chosen(*cooling, none), std::string{"1.2.0"});

    // Nothing old enough: the report says which version was excluded and why.
    auto requirement = fs::write_file(dir.path / "cx.toml", "[package]\nname = \"app\"\nversion = \"0.1.0\"\n\n"
                                                            "[dependencies]\nfmt = \"^1.2\"\n\n[resolver]\n"
                                                            "cooldown = \"3d\"\n")
                           .and_then([&] { return load_manifest(dir.path); });
    REQUIRE_OK(requirement);
    const auto failed = solve_versions(*requirement, at_december);
    REQUIRE(!failed);
    CHECK(failed.error().message().contains("`fmt` 1.2.0 is excluded (published 2026-11-30T00:00:00Z, cooldown 3d); "
                                            "newer versions wait until they are old enough (`cx update fmt "
                                            "--cooldown 0` takes them now)"));
}

TEST_CASE("exclude-newer: locked versions always win, and undated versions count as old") {
    Registry registry{true};
    TempDir dir;
    auto manifest = root(dir, "cooldown = \"7d\"\n");
    REQUIRE_OK(manifest);
    const auto source = "registry+" + registry.dir.path.string();
    Lockfile lock;
    lock.packages.push_back({.name = "fmt", .version = "1.2.0", .source = source});
    REQUIRE_OK(fs::write_file(manifest->lockfile_path(), serialize_lockfile(lock)));
    const ResolveOptions at_december{.now = december()};
    // 1.3.0 has no date, so the cooldown can't hold it back; locked 1.2.0 stays without `cx update`.
    CHECK_EQ(chosen(*manifest, at_december), std::string{"1.2.0"});
    // `cx update fmt` keeps 1.2.0 a candidate (a cooldown never downgrades) and takes the undated 1.3.0.
    auto update = at_december;
    update.update_packages = {"fmt"};
    CHECK_EQ(chosen(*manifest, update), std::string{"1.3.0"});

    // `exclude-newer` can go back further than cx.lock, but undated versions still count as old enough.
    auto as_of = root(dir, "exclude-newer = \"2026-11-02\"\n");
    REQUIRE_OK(as_of);
    auto full = at_december;
    full.update = true;
    CHECK_EQ(chosen(*as_of, full), std::string{"1.3.0"});
    auto capped = fs::write_file(dir.path / "cx.toml", "[package]\nname = \"app\"\nversion = \"0.1.0\"\n\n"
                                                       "[dependencies]\nfmt = \"<1.3\"\n\n[resolver]\n"
                                                       "exclude-newer = \"2026-11-02\"\n")
                      .and_then([&] { return load_manifest(dir.path); });
    REQUIRE_OK(capped);
    CHECK_EQ(chosen(*capped, full), std::string{"1.0.0"});
}

TEST_CASE("exclude-newer: cx outdated's held-back column") {
    discover::OutdatedRow fmt{.member = "",
                              .name = "fmt",
                              .kind = "normal",
                              .locked = "1.1.0",
                              .compatible = "1.1.0",
                              .latest = "1.2.0",
                              .held_back = "1.2.0"};
    discover::OutdatedRow other{
        .member = "", .name = "zlib", .kind = "normal", .locked = "1.0.0", .compatible = "1.0.0", .latest = "1.0.0"};
    CHECK(fmt.outdated());
    CHECK(!other.outdated());
    CHECK_EQ(discover::format_outdated({fmt, other}), "Name   Locked   Compatible   Latest   Held back   Kind\n"
                                                      "fmt    1.1.0    1.1.0        1.2.0    1.2.0       normal\n"
                                                      "zlib   1.0.0    1.0.0        1.0.0    -           normal\n");
    CHECK(discover::outdated_message(fmt).dump().contains("\"held_back\":\"1.2.0\""));
    CHECK(!discover::outdated_message(other).dump().contains("held_back"));

    Registry registry;
    TempDir dir;
    auto manifest = root(dir, "cooldown = \"3d\"\n");
    REQUIRE_OK(manifest);
    const auto rows = discover::outdated(*manifest, {&*manifest}, {.depth = 1, .resolve = {.now = december()}});
    REQUIRE_OK(rows);
    REQUIRE(rows->size() == 1);
    CHECK_EQ(rows->front().compatible, std::optional<std::string>{"1.1.0"});
    CHECK_EQ(rows->front().latest, std::optional<std::string>{"1.2.0"});
    CHECK_EQ(rows->front().held_back, std::optional<std::string>{"1.2.0"});
}
