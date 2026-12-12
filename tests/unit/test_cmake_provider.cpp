/**
 * @file test_cmake_provider.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for cx dependencies in plain CMake projects (roadmap 68): the provider's CMake and presets.
 */
#include "test.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/cmake_provider.hpp"
#include "cx/formats/json.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-provider-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// A `build = "cmake"` root depending on the cx package `my-dep`, a plain CMake `gtest` and system `ZLIB`.
Result<Resolution> resolution(const TempDir& dir) {
    const auto app = dir.path / "app";
    const auto dep = dir.path / "my-dep";
    for (const auto& [file, text] : std::initializer_list<std::pair<std::filesystem::path, std::string_view>>{
             {app / "CMakeLists.txt", "project(app)\n"},
             {app / "src" / "main.cpp", "int main() {}\n"},
             {app / "cx.toml", "[package]\nname = \"app\"\nbuild = \"cmake\"\n"},
             {dep / "cx.toml", "[package]\nname = \"my-dep\"\nversion = \"1.2.3\"\n"},
             {dep / "src" / "dep.cpp", "int dep() { return 1; }\n"},
             {dep / "include" / "my-dep" / "dep.hpp", "int dep();\n"}}) {
        if (auto written = fs::write_file(file, text); !written) {
            return forward_error(written);
        }
    }
    auto root = load_manifest(app);
    auto dep_manifest = load_manifest(dep);
    if (!root || !dep_manifest) {
        return forward_error(!root ? root : dep_manifest);
    }
    Resolution res;
    res.root = std::move(*root);
    res.root_dependencies = {"my-dep", "gtest", "zlib"};
    ResolvedPackage native;
    native.name = "my-dep";
    native.kind = ResolvedPackage::Kind::Native;
    native.source_dir = dep;
    native.version = Version{1, 2, 3, {}, {}};
    native.manifest = std::move(*dep_manifest);
    res.packages.push_back(std::move(native));
    ResolvedPackage gtest;
    gtest.name = "gtest";
    gtest.kind = ResolvedPackage::Kind::CMake;
    gtest.source_dir = dir.path / "googletest";
    gtest.declaration.targets = {"GTest::gtest"};
    res.packages.push_back(std::move(gtest));
    ResolvedPackage zlib;
    zlib.name = "zlib";
    zlib.kind = ResolvedPackage::Kind::System;
    zlib.declaration.system.package = "ZLIB";
    res.packages.push_back(std::move(zlib));
    return res;
}

} // namespace

TEST_CASE("cmake_provider: the dependencies' project leaves the root out") {
    TempDir dir;
    auto res = resolution(dir);
    REQUIRE_OK(res);
    // Only the cx package: the CMake one would need its sources.
    res->packages.resize(1);
    const auto cmake = generate_provider_cmake(*res);
    REQUIRE_OK(cmake);
    CHECK(cmake->find("project(\"cx_dependencies\"") != std::string::npos);
    CHECK(cmake->find("add_library(my-dep::my-dep ALIAS cx_my_dep)") != std::string::npos);
    CHECK(cmake->find("cx_app") == std::string::npos);
    CHECK(cmake->find("project(\"app\"") == std::string::npos);
}

TEST_CASE("cmake_provider: a build = \"cmake\" dependency is an error") {
    TempDir dir;
    auto res = resolution(dir);
    REQUIRE_OK(res);
    res->packages.resize(1);
    res->packages[0].manifest->cmake_build = true;
    CHECK_ERR(generate_provider_cmake(*res));
    CHECK_ERR(generate_cmake(*res));
}

TEST_CASE("cmake_provider: provided names, variables and the script") {
    TempDir dir;
    const auto res = resolution(dir);
    REQUIRE_OK(res);
    const auto names = cmake_provider::provided_packages(*res);
    CHECK_EQ(names.size(), std::size_t{3});
    REQUIRE(names.contains("my-dep"));
    CHECK_EQ(names.find("my-dep")->second, std::string{"1.2.3"});
    CHECK(names.contains("my_dep"));
    CHECK(names.contains("gtest"));
    CHECK(!names.contains("zlib")); // a system package: CMake's own search finds it

    const auto vars = cmake_provider::variables_from_arguments({"-DCX_VCPKG_PREFIX=/v/x64", "-DA:PATH=b", "-G", "x"});
    REQUIRE(vars.size() == 2);
    CHECK_EQ(vars[0].first, std::string{"CX_VCPKG_PREFIX"});
    CHECK_EQ(vars[0].second, std::string{"/v/x64"});
    CHECK_EQ(vars[1].first, std::string{"A"});

    const cmake_provider::Script script{.root = "/p",
                                        .provider_dir = "/p/target/cx/provider",
                                        .cx_program = "/bin/cx",
                                        .manifest_hash = "aaaa",
                                        .lock_hash = "bbbb",
                                        .packages = names,
                                        .variables = vars,
                                        .arguments = {"--features", "json"}};
    const auto text = cmake_provider::provider_script(script);
    CHECK(text.find("cmake_language(SET_DEPENDENCY_PROVIDER _cx_provide") != std::string::npos);
    CHECK(text.find("SUPPORTED_METHODS FIND_PACKAGE FETCHCONTENT_MAKEAVAILABLE_SERIAL") != std::string::npos);
    CHECK(text.find("STREQUAL \"aaaa\" OR NOT _cx_lock_hash STREQUAL \"bbbb\"") != std::string::npos);
    CHECK(text.find("set(_cx_arguments cmake-provider \"--features\" \"json\")") != std::string::npos);
    CHECK(text.find("set(_cx_provided_packages \"gtest;my-dep;my_dep\")") != std::string::npos);
    CHECK(text.find("set(_cx_provided_version_my-dep \"1.2.3\")") != std::string::npos);
    CHECK(text.find("set(CX_VCPKG_PREFIX \"/v/x64\")") != std::string::npos);
    CHECK(text.find("add_subdirectory(\"/p/target/cx/provider\"") != std::string::npos);
    CHECK(text.find("execute_process(COMMAND \"/bin/cx\"") != std::string::npos);
    CHECK(cmake_provider::bootstrap_script().find("cmake-provider") != std::string::npos);
}

TEST_CASE("cmake_provider: the cx preset in CMakePresets.json") {
    const auto fresh = cmake_provider::presets_with_cx(std::nullopt);
    REQUIRE_OK(fresh);
    REQUIRE(fresh->has_value());
    const auto doc = json::parse(**fresh);
    REQUIRE_OK(doc);
    const auto* presets = doc->find("configurePresets");
    REQUIRE(presets != nullptr && presets->as_array() != nullptr);
    CHECK_EQ(*presets->as_array()->front().find("name")->as_string(), std::string{"cx"});
    CHECK((**fresh).find("${sourceDir}/cx-provider.cmake") != std::string::npos);

    const auto added = cmake_provider::presets_with_cx(
        R"({"version": 6, "configurePresets": [{"name": "default", "binaryDir": "build"}]})");
    REQUIRE_OK(added);
    REQUIRE(added->has_value());
    const auto both = json::parse(**added);
    REQUIRE_OK(both);
    CHECK_EQ(both->find("configurePresets")->as_array()->size(), std::size_t{2});
    CHECK_EQ(both->find("version")->as_integer().value_or(0), std::int64_t{6});

    const auto kept = cmake_provider::presets_with_cx(R"({"configurePresets": [{"name": "cx"}]})");
    REQUIRE_OK(kept);
    CHECK(!kept->has_value());
    CHECK_ERR(cmake_provider::presets_with_cx("not json"));
}
