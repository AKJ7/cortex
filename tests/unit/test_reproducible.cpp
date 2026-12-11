/**
 * @file test_reproducible.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for reproducible builds (roadmap 52): path maps, `SOURCE_DATE_EPOCH` and output hashes.
 */
#include "test.hpp"

#include "cx/buildsys/reproducible.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-repro-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

} // namespace

TEST_CASE("reproducible: path maps") {
    const auto maps = reproducible::prefix_maps("/home/me/app/", std::filesystem::path{"/home/me/.cache/cx"});
    REQUIRE(maps.size() == 2u);
    CHECK_EQ(maps[0], std::string{"/home/me/app=."});
    CHECK_EQ(maps[1], std::string{"/home/me/.cache/cx=/cx"}); // last: wins for a cache inside the project
    CHECK_EQ(reproducible::prefix_maps("/p/./x/..", std::nullopt).size(), std::size_t{1});
    CHECK_EQ(reproducible::prefix_maps("/p/./x/..", std::nullopt)[0], std::string{"/p=."});
}

TEST_CASE("reproducible: SOURCE_DATE_EPOCH: the environment, else the last commit, else 0") {
    auto env = reproducible::source_date_epoch(std::string{"1700000000"}, std::string{"1800000000"});
    REQUIRE_OK(env);
    CHECK_EQ(*env, std::string{"1700000000"});
    auto git = reproducible::source_date_epoch(std::nullopt, std::string{"1800000000"});
    REQUIRE_OK(git);
    CHECK_EQ(*git, std::string{"1800000000"});
    auto none = reproducible::source_date_epoch(std::string{""}, std::nullopt);
    REQUIRE_OK(none);
    CHECK_EQ(*none, std::string{"0"});
    CHECK_ERR(reproducible::source_date_epoch(std::string{"yesterday"}, std::nullopt));
}

TEST_CASE("reproducible: output hashes, their file and comparisons") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "app", "binary"));
    REQUIRE_OK(fs::write_file(dir.path / "examples" / "demo", "example"));
    auto outputs =
        reproducible::hash_outputs(dir.path, {dir.path / "app", dir.path / "examples" / "demo", dir.path / "missing"});
    REQUIRE_OK(outputs);
    REQUIRE(outputs->size() == 2u);
    const auto text = reproducible::format_outputs(*outputs);
    CHECK(text.starts_with(outputs->begin()->second + "  app\n"));
    CHECK(text.contains("  examples/demo\n"));
    auto parsed = reproducible::parse_outputs(text);
    REQUIRE_OK(parsed);
    CHECK(*parsed == *outputs);
    CHECK_ERR(reproducible::parse_outputs("abc app\n"));

    auto other = *outputs;
    other["app"] = std::string(64, '0');
    other.erase("examples/demo");
    other["lib.a"] = std::string(64, '1');
    const auto result = reproducible::compare(*outputs, other);
    CHECK(!result.same());
    CHECK(result.differ == std::vector<std::string>{"app"});
    CHECK(result.missing == std::vector<std::string>{"examples/demo", "lib.a"});
    CHECK(reproducible::compare(*outputs, *outputs).same());
}
