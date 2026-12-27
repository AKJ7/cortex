/**
 * @file test_limits.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for hostile input: the limits of archives and nesting (just under and just over each), names
 * and links that try to leave the destination, and inputs that once overflowed.
 */
#include "test.hpp"

#include "cx/config/config.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/diff.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/limits.hpp"
#include "cx/formats/spdx.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/zip.hpp"
#include "cx/project/cfg.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace cx;
using archive::Limits;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-limits-{:x}", rd());
        (void)fs::create_directories(path / "out");
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    [[nodiscard]] std::filesystem::path out() const { return path / "out"; }
};

/// A tar entry of `type` ('0' file, '1' hard link, '2' symbolic link).
std::string entry(std::string_view name, char type, std::string_view content, std::string_view link = {}) {
    std::string header(512, '\0');
    header.replace(0, name.size(), name);
    header.replace(100, 7, "0000644");
    header.replace(124, 11, std::format("{:011o}", content.size()));
    header[156] = type;
    header.replace(157, link.size(), link);
    header.replace(257, 5, "ustar");
    header.replace(263, 2, "00");
    header.replace(148, 8, 8, ' ');
    std::uint64_t sum = 0;
    for (const unsigned char c : header) {
        sum += c;
    }
    header.replace(148, 6, std::format("{:06o}", sum));
    header[154] = '\0';
    std::string out = header + std::string{content};
    out.append((512 - content.size() % 512) % 512, '\0');
    return out;
}

const std::string kEnd(1024, '\0');

std::string repeat(std::string_view text, std::size_t n) {
    std::string out;
    for (std::size_t i = 0; i < n; ++i) {
        out += text;
    }
    return out;
}

template <typename T>
bool fails_with(const Result<T>& result, std::string_view text) {
    return !result && result.error().message().find(text) != std::string::npos;
}

} // namespace

TEST_CASE("limits: an archive's size, entries and path length") {
    TempDir dir;
    const auto tar = entry("a", '0', std::string(600, 'x')) + entry("b", '0', std::string(400, 'y')) + kEnd;
    CHECK_OK(archive::untar(tar, dir.out(), {.limits = {.max_size = 1000}}));
    CHECK(fails_with(archive::untar(tar, dir.out(), {.limits = {.max_size = 999}}),
                     "more than the limit of 999 bytes; if you trust it, raise `archive.max-size` in config.toml"));
    CHECK_OK(archive::untar(tar, dir.out(), {.limits = {.max_entries = 2}}));
    CHECK(fails_with(archive::untar(tar, dir.out(), {.limits = {.max_entries = 1}}), "`archive.max-entries`"));

    const auto named = entry(std::string(50, 'n'), '0', "x") + kEnd;
    CHECK_OK(archive::untar(named, dir.out(), {.limits = {.max_path = 50}}));
    CHECK(fails_with(archive::untar(named, dir.out(), {.limits = {.max_path = 49}}), "`archive.max-path`"));
    // A server's own limit isn't in config.toml.
    const auto server = archive::untar(tar, dir.out(), {.limits = {.max_size = 999, .configurable = false}});
    REQUIRE(!server);
    CHECK(server.error().message().find("config.toml") == std::string::npos);
}

TEST_CASE("limits: the copies made for hard links count") {
    TempDir dir;
    auto tar = entry("a", '0', std::string(1000, 'x'));
    for (int i = 0; i < 9; ++i) {
        tar += entry(std::format("l{}", i), '1', "", "a");
    }
    tar += kEnd;
    CHECK_OK(archive::untar(tar, dir.out(), {.limits = {.max_size = 10'000}}));
    TempDir again;
    CHECK(fails_with(archive::untar(tar, again.out(), {.limits = {.max_size = 9'999}}), "`archive.max-size`"));
}

TEST_CASE("limits: the compression ratio counts past 64 MiB") {
    const Limits limits{.max_ratio = 100};
    const auto floor = Limits::kRatioFloor;
    CHECK_OK(limits.check_size(floor, 1));
    CHECK(fails_with(limits.check_size(floor + 1, 1), "more than 100 times its size"));
    const std::uint64_t packed = 1 << 20;
    CHECK_OK(limits.check_size(packed * 100, packed));
    CHECK_ERR(limits.check_size(packed * 100 + 1, packed));
    CHECK_OK(Limits::unlimited().check_size(UINT64_MAX, 1));

    const auto bomb = archive::gzip(std::string(floor + 1, '\0'));
    CHECK(fails_with(archive::gunzip(bomb, Limits{.max_ratio = 100}), "`archive.max-ratio`"));
    const auto small = archive::gzip(std::string(1000, 'x'));
    CHECK_OK(archive::gunzip(small, Limits{.max_size = 1000}));
    CHECK(fails_with(archive::gunzip(small, Limits{.max_size = 999}), "`archive.max-size`"));
    CHECK(fails_with(archive::gunzip("not gzip at all, really", Limits{}), "gzip"));
}

TEST_CASE("limits: zip archives") {
    TempDir dir;
    const auto zip =
        zip::write({{.path = "a", .content = std::string(600, 'x')}, {.path = "bb", .content = std::string(400, 'y')}});
    REQUIRE_OK(zip);
    CHECK_OK(zip::extract(*zip, dir.out(), {.max_size = 1000, .max_entries = 2, .max_path = 2}));
    CHECK(fails_with(zip::extract(*zip, dir.out(), {.max_size = 999}), "`archive.max-size`"));
    CHECK(fails_with(zip::extract(*zip, dir.out(), {.max_entries = 1}), "`archive.max-entries`"));
    CHECK(fails_with(zip::extract(*zip, dir.out(), {.max_path = 1}), "`archive.max-path`"));
    const auto list = zip::entries(*zip);
    REQUIRE_OK(list);
    auto lying = list->front();
    lying.size = 0xFFFFFFF0U; // nothing reserves what an entry claims
    CHECK_ERR(zip::read(*zip, lying));
}

TEST_CASE("limits: no link is made through another link") {
    TempDir dir;
    // `c` looks as if it stayed inside, but `a/b` is a link, so it leads above the destination.
    const auto climbs =
        entry("p/a/keep", '0', "x") + entry("p/a/b", '2', "", "..") + entry("p/c", '2', "", "a/b/../..") + kEnd;
    CHECK(fails_with(archive::untar(climbs, dir.out()), "goes up again after another link"));
    TempDir other;
    const auto below =
        entry("p/x/keep", '0', "x") + entry("p/l", '2', "", "x") + entry("p/l/planted", '2', "", "y") + kEnd;
    CHECK(fails_with(archive::untar(below, other.out()), "below the symbolic link `p/l`"));
    CHECK(!fs::exists(other.out() / "p" / "x" / "planted"));

    // A macOS framework's links go through each other, but never up.
    TempDir mac;
    const auto framework = entry("F/Versions/A/F", '0', "lib") + entry("F/Versions/Current", '2', "", "A") +
                           entry("F/F", '2', "", "Versions/Current/F") + kEnd;
    CHECK_OK(archive::untar(framework, mac.out()));
    CHECK_EQ(fs::read_file(mac.out() / "F" / "F").value_or("<missing>"), "lib");
}

TEST_CASE("limits: names with a NUL byte are refused") {
    TempDir dir;
    // Not `..` for a check of the whole component, but `..` for the operating system.
    const std::string record{"14 path=..\0/x\n", 14};
    CHECK_ERR(archive::untar(entry("h", 'x', record) + entry("f", '0', "x") + kEnd, dir.out()));
    const auto zip = zip::write({{.path = std::string{"a\0b", 3}, .content = "x"}});
    if (zip) {
        CHECK_ERR(zip::extract(*zip, dir.out()));
    }
}

TEST_CASE("limits: nesting in TOML, JSON, SPDX expressions and conditions") {
    const auto deep = [](std::size_t n) { return "a = " + repeat("[", n) + repeat("]", n) + "\n"; };
    CHECK_OK(toml::parse(deep(archive::kMaxNesting)));
    CHECK(fails_with(toml::parse(deep(archive::kMaxNesting + 1)), "nested more than 128 levels deep"));
    CHECK_ERR(toml::parse("a = " + repeat("{b=", 200'000)));
    const auto key = [](std::size_t n) { return "a" + repeat(".a", n - 1); };
    CHECK_OK(toml::parse(key(archive::kMaxNesting) + " = 1\n"));
    CHECK(fails_with(toml::parse(key(archive::kMaxNesting + 1) + " = 1\n"), "more than 128 parts"));
    CHECK_ERR(toml::parse("[" + key(100'000) + "]\n"));
    CHECK_ERR(toml::parse("x = { " + key(100) + " = { " + key(100) + " = [] } }\n"));

    CHECK_OK(json::parse(repeat("[", 256) + repeat("]", 256)));
    CHECK(fails_with(json::parse(repeat("[", 200'000)), "nested more than 256 levels deep"));

    const auto spdx = [](std::size_t n) { return repeat("(", n) + "MIT" + repeat(")", n); };
    CHECK_OK(spdx::parse(spdx(archive::kMaxNesting)));
    CHECK(fails_with(spdx::parse(spdx(archive::kMaxNesting + 1)), "nested more than 128 levels deep"));

    const auto cfg = [](std::size_t n) { return "cfg(" + repeat("all(", n) + "unix" + repeat(")", n + 1); };
    CHECK_OK(cfg::parse(cfg(archive::kMaxNesting)));
    CHECK(fails_with(cfg::parse(cfg(archive::kMaxNesting + 1)), "nested more than 128 levels deep"));
}

TEST_CASE("limits: numbers with two signs, and huge line numbers in a diff") {
    for (const auto* number : {"--9223372036854775808", "+-5", "-+5", "--1.5", "-", "+", "0x-5", "9223372036854775808",
                               "-9223372036854775809"}) {
        CHECK_ERR(toml::parse(std::format("a = {}\n", number)));
    }
    const auto lowest = toml::parse("a = -9223372036854775808\n");
    REQUIRE_OK(lowest);
    CHECK_EQ(lowest->find("a")->second.as_integer(), INT64_MIN);

    for (const auto* range : {"-9223372036854775807,1 +1 @@", "-18446744073709551615,1 +1,1 @@"}) {
        CHECK_ERR(diff::parse(std::format("--- a/f\n+++ b/f\n@@ {}\n-one\n+1\n", range), "t"));
    }
}

TEST_CASE("limits: [archive] in config.toml") {
    const auto table = toml::parse("[archive]\nmax-size = \"8GiB\"\nmax-entries = 7\nmax-ratio = 8\nmax-path = 9\n");
    REQUIRE_OK(table);
    const auto config = config::merge({{.origin = "user", .table = *table, .base = {}}});
    REQUIRE_OK(config);
    const auto limits = config->archive_limits();
    CHECK_EQ(limits.max_size, std::uint64_t{8} << 30);
    CHECK_EQ(limits.max_entries, 7u);
    CHECK_EQ(limits.max_ratio, 8u);
    CHECK_EQ(limits.max_path, 9u);
    CHECK_EQ(config::Config{}.archive_limits().max_entries, Limits{}.max_entries);
    for (const auto* bad : {"max-size = \"lots\"", "max-size = \"0\"", "max-entries = 0", "max-ratio = \"8\""}) {
        const auto parsed = toml::parse(std::format("[archive]\n{}\n", bad));
        REQUIRE_OK(parsed);
        CHECK_ERR(config::merge({{.origin = "user", .table = *parsed, .base = {}}}));
    }
}
