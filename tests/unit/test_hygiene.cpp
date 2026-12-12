/**
 * @file test_hygiene.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for unused dependencies and feature combinations (roadmap 67).
 */
#include "test.hpp"

#include "cx/commands/hygiene.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace cx;

namespace {

using Strings = std::vector<std::string>;

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-hygiene-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Manifest with_features() {
    Manifest m;
    m.name = "demo";
    Dependency zlib;
    zlib.name = "zlib";
    zlib.optional = true;
    m.dependencies.push_back(zlib);
    m.features = {
        {"default", {"json"}},          {"json", {}}, {"xml", {}}, {"compress", {"dep:zlib"}},
        {"formats", {"json", "xml"}},   // only enables features: folded
        {"fast", {"json", "dep:zlib"}}, // implies json and zlib
    };
    return m;
}

std::vector<Strings> features_of(const std::vector<hygiene::FeatureSet>& sets) {
    std::vector<Strings> out;
    for (const auto& set : sets) {
        out.push_back(set.all ? Strings{"<all>"} : set.features);
    }
    return out;
}

} // namespace

TEST_CASE("hygiene: leaf features fold groups and include optional dependencies") {
    CHECK_EQ(hygiene::leaf_features(with_features()), (Strings{"compress", "fast", "json", "xml", "zlib"}));
}

TEST_CASE("hygiene: enabled features follow what each one turns on") {
    const auto m = with_features();
    CHECK_EQ(hygiene::enabled_features(m, {.features = {"compress"}}), (Strings{"compress", "zlib"}));
    CHECK_EQ(hygiene::enabled_features(m, {.features = {"formats"}}), (Strings{"formats", "json", "xml"}));
    CHECK(hygiene::enabled_features(m, {}).empty());
    CHECK_EQ(hygiene::enabled_features(m, {.all = true}).size(), std::size_t{7});
}

TEST_CASE("hygiene: each feature, plus none and all") {
    const auto sets = hygiene::feature_sets(with_features(), hygiene::Combinations::EachFeature, std::nullopt);
    CHECK_EQ(features_of(sets),
             (std::vector<Strings>{{}, {"compress"}, {"fast"}, {"json"}, {"xml"}, {"zlib"}, {"<all>"}}));
    CHECK_EQ(hygiene::flags(sets[0]), std::string{"--no-default-features"});
    CHECK_EQ(hygiene::flags(sets[1]), std::string{"--no-default-features --features compress"});
    CHECK_EQ(hygiene::flags(sets.back()), std::string{"--all-features"});
    const auto none = hygiene::selection(sets[0]);
    CHECK(none.no_default_features);
    CHECK(!none.all_features);
    CHECK(hygiene::selection(sets.back()).all_features);
}

TEST_CASE("hygiene: the powerset with a depth drops sets equal once implied features are on") {
    auto m = with_features();
    const auto sets = hygiene::feature_sets(m, hygiene::Combinations::Powerset, 2);
    // {compress, zlib} is {compress}; {fast, json} and {fast, zlib} are {fast}.
    const auto all = features_of(sets);
    CHECK(std::ranges::contains(all, Strings{"compress", "xml"}));
    CHECK(!std::ranges::contains(all, Strings{"compress", "zlib"}));
    CHECK(!std::ranges::contains(all, Strings{"fast", "json"}));
    CHECK(!std::ranges::contains(all, Strings{"fast", "zlib"}));
    CHECK(std::ranges::contains(all, Strings{"fast", "xml"}));
    for (const auto& set : sets) {
        CHECK(set.all || set.features.size() <= 2);
    }
    // `skip-feature-sets` leaves sets out.
    m.metadata_cx.skip_feature_sets = {{"json", "xml"}, {}};
    const auto skipped = features_of(hygiene::feature_sets(m, hygiene::Combinations::Powerset, 2));
    CHECK(!std::ranges::contains(skipped, Strings{"json", "xml"}));
    CHECK(!std::ranges::contains(skipped, Strings{}));
    // Without a depth, every combination: one per distinct set of enabled features.
    const auto full = hygiene::feature_sets(with_features(), hygiene::Combinations::Powerset, std::nullopt);
    CHECK(full.size() > sets.size());
}

TEST_CASE("hygiene: dependencies used through any file, skipped when undecidable") {
    TempDir dir;
    const auto root = dir.path / "pkg";
    REQUIRE_OK(fs::write_file(root / "include" / "pkg" / "api.hpp", "#include <fmt/core.h>\n"));
    REQUIRE_OK(fs::write_file(root / "src" / "a.cpp",
                              "#include \"pkg/api.hpp\"\n#if CX_FEATURE_PKG_JSON\n#include <json/json.hpp>\n#endif\n"));
    REQUIRE_OK(fs::write_file(root / "tests" / "t.cpp", "#include <check/check.hpp>\n"));
    REQUIRE_OK(fs::write_file(dir.path / "fmt" / "include" / "fmt" / "core.h", ""));
    REQUIRE_OK(fs::write_file(dir.path / "json" / "include" / "json" / "json.hpp", ""));
    REQUIRE_OK(fs::write_file(dir.path / "spdlog" / "include" / "spdlog" / "spdlog.h", ""));
    REQUIRE_OK(fs::write_file(dir.path / "check" / "include" / "check" / "check.hpp", ""));
    REQUIRE_OK(fs::write_file(dir.path / "unit" / "include" / "unit" / "unit.hpp", ""));
    REQUIRE_OK(fs::write_file(dir.path / "kept" / "include" / "kept" / "kept.hpp", ""));

    Manifest m;
    m.name = "pkg";
    m.root = root;
    for (const auto* name : {"fmt", "json", "spdlog", "linkonly", "zlib", "kept"}) {
        Dependency d;
        d.name = name;
        m.dependencies.push_back(d);
    }
    for (const auto* name : {"check", "unit"}) {
        Dependency d;
        d.name = name;
        m.dev_dependencies.push_back(d);
    }
    m.metadata_cx.used_dependencies = {"kept"};

    std::map<std::string, visibility::DependencyHeaders> headers;
    for (const auto* name : {"fmt", "json", "spdlog", "check", "unit", "kept"}) {
        headers[name] = {.name = name, .include_dirs = {dir.path / name / "include"}, .aliases = {}};
    }
    // A library without headers, and a system package: never reported.
    headers["linkonly"] = {.name = "linkonly", .include_dirs = {dir.path / "linkonly" / "include"}, .aliases = {}};
    headers["zlib"] = {.name = "zlib", .include_dirs = {}, .aliases = {"ZLIB"}};

    const auto includes = hygiene::package_includes(m, {});
    REQUIRE_OK(includes);
    CHECK(std::ranges::contains(*includes, std::string{"json/json.hpp"}));
    const auto unused = hygiene::unused_dependencies(m, *includes, headers);
    REQUIRE(unused.size() == 2);
    CHECK_EQ(unused[0].name, std::string{"spdlog"});
    CHECK_EQ(unused[0].section, std::string{"dependencies"});
    CHECK_EQ(unused[1].name, std::string{"unit"});
    CHECK_EQ(unused[1].section, std::string{"dev-dependencies"});
    const auto message = hygiene::unused_message("pkg", unused[1]);
    CHECK(message.find("`cx remove --dev unit`") != std::string::npos);
    CHECK(message.find("used-dependencies = [\"unit\"]") != std::string::npos);
}
