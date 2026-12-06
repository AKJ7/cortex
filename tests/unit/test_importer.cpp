/**
 * @file test_importer.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx init --from`: the CMake tokenizer and reader, vcpkg.json and merging.
 */
#include "test.hpp"

#include "cx/formats/json.hpp"
#include "cx/project/importer.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace cx;
using importer::DependencyDraft;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        // Canonical, as the importer's paths are (macOS's temp directory is a symlink).
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

const DependencyDraft* dep(const importer::Draft& draft, std::string_view name) {
    const auto it = std::ranges::find(draft.dependencies, name, &DependencyDraft::name);
    return it == draft.dependencies.end() ? nullptr : &*it;
}

bool has_note(const importer::Draft& draft, std::string_view text) {
    return std::ranges::any_of(draft.notes, [&](const std::string& n) { return n.find(text) != std::string::npos; });
}

/// Imports `cmake` (as the package's CMakeLists.txt) with `files` created first.
Result<importer::Draft> import_cmake(const TempDir& dir, std::string_view cmake,
                                     const std::vector<std::pair<std::string, std::string>>& files = {}) {
    for (const auto& [name, content] : files) {
        (void)fs::write_file(dir.path / name, content);
    }
    (void)fs::write_file(dir.path / "CMakeLists.txt", cmake);
    return importer::from_cmake(dir.path / "CMakeLists.txt", dir.path);
}

} // namespace

TEST_CASE("json: parsing values") {
    const auto doc = json::parse(R"( {"a": [1, -2.5, true, false, null], "s": "x\"\\\/\né😀",
                                     "o": {}, "e": []} )");
    REQUIRE_OK(doc);
    const auto* a = doc->find("a");
    REQUIRE(a != nullptr && a->as_array() != nullptr);
    CHECK_EQ(a->as_array()->size(), 5u);
    CHECK_EQ((*a->as_array())[2].as_bool(), std::optional{true});
    CHECK((*a->as_array())[4].is_null());
    CHECK_EQ(*doc->find("s")->as_string(), std::string{"x\"\\/\n\xc3\xa9\xf0\x9f\x98\x80"});
    CHECK(doc->find("o")->as_object()->empty());
    CHECK(doc->find("missing") == nullptr);
    // The last of duplicate keys wins.
    CHECK_EQ(*json::parse(R"({"k": "1", "k": "2"})")->find("k")->as_string(), std::string{"2"});
    // Round trip through the writer.
    CHECK_EQ(json::parse(R"({"n":[1,2],"b":false})")->dump(), std::string{R"({"n":[1,2],"b":false})"});
}

TEST_CASE("json: errors name the place") {
    const auto bad = json::parse("{\n  \"a\": [1,]\n}");
    REQUIRE(!bad);
    CHECK(bad.error().message().find("line 2") != std::string::npos);
    CHECK_ERR(json::parse(""));
    CHECK_ERR(json::parse("{} x"));
    CHECK_ERR(json::parse("\"unterminated"));
    CHECK_ERR(json::parse("\"bad \\q escape\""));
    CHECK_ERR(json::parse("\"tab\there\""));
    CHECK_ERR(json::parse("{\"a\" 1}"));
    CHECK_ERR(json::parse("01x"));
    CHECK_ERR(json::parse(std::string(1000, '[') + std::string(1000, ']'))); // too deep, not a crash
}

TEST_CASE("importer: tokenizing CMake") {
    const auto commands = importer::tokenize_cmake(R"(# a comment
Project(demo LANGUAGES CXX) #[[ a bracket
comment ]]
set(X "quoted ${Y} \"q\"" [=[bracket ]] text]=] unquoted;list A="b c")
if((A AND B) OR C)
endif()
)");
    REQUIRE_OK(commands);
    REQUIRE(commands->size() == 4u);
    CHECK_EQ((*commands)[0].name, std::string{"project"});
    CHECK_EQ((*commands)[0].line, 2);
    const auto& set = (*commands)[1];
    CHECK_EQ(set.line, 4);
    REQUIRE(set.arguments.size() == 5u);
    CHECK_EQ(set.arguments[1].text, std::string{"quoted ${Y} \"q\""});
    CHECK(set.arguments[1].quoted);
    CHECK_EQ(set.arguments[2].text, std::string{"bracket ]] text"});
    CHECK_EQ(set.arguments[3].text, std::string{"unquoted;list"});
    CHECK(!set.arguments[3].quoted);
    CHECK_EQ(set.arguments[4].text, std::string{"A=\"b c\""}); // legacy quotes stay
    CHECK_EQ((*commands)[2].arguments.size(), 7u);             // ( A AND B ) OR C
    CHECK_ERR(importer::tokenize_cmake("set(X"));
    CHECK_ERR(importer::tokenize_cmake("set(X \"open)"));
    CHECK_ERR(importer::tokenize_cmake("(nothing)"));
}

TEST_CASE("importer: vcpkg platform expressions") {
    CHECK_EQ(importer::vcpkg_platform("windows"), std::optional<std::string>{"cfg(windows)"});
    CHECK_EQ(importer::vcpkg_platform("!windows"), std::optional<std::string>{"cfg(not(windows))"});
    CHECK_EQ(importer::vcpkg_platform("linux | osx"),
             std::optional<std::string>{R"(cfg(any(target_os = "linux", target_os = "macos")))"});
    CHECK_EQ(importer::vcpkg_platform("x64 & (linux, windows)"),
             std::optional<std::string>{R"(cfg(all(target_arch = "x86_64", any(target_os = "linux", windows))))"});
    CHECK(!importer::vcpkg_platform("windows & !uwp"));
    CHECK(!importer::vcpkg_platform("static"));
    CHECK(!importer::vcpkg_platform("windows &"));
}

TEST_CASE("importer: vcpkg.json") {
    const auto draft = importer::from_vcpkg(R"({
      "name": "demo", "version-string": "1.2", "description": ["One", "two"], "license": "MIT",
      "builtin-baseline": "0123",
      "dependencies": [
        "fmt",
        { "name": "curl", "default-features": false, "features": ["ssl", { "name": "http2" }] },
        { "name": "gtest" },
        { "name": "wil", "platform": "windows" },
        { "name": "openssl", "version>=": "3.0.2#1" },
        { "name": "qtbase", "platform": "uwp" },
        { "name": "protobuf", "host": true },
        { "name": "boost-asio" },
        "my-port"
      ]
    })");
    REQUIRE_OK(draft);
    CHECK_EQ(draft->name, std::optional<std::string>{"demo"});
    CHECK_EQ(draft->version, std::optional<std::string>{"1.2.0"});
    CHECK_EQ(draft->description, std::optional<std::string>{"One two"});
    CHECK_EQ(draft->license, std::optional<std::string>{"MIT"});
    const auto* fmt = dep(*draft, "fmt");
    REQUIRE(fmt != nullptr);
    CHECK(fmt->source == DependencyDraft::Source::Vcpkg);
    CHECK(fmt->targets == std::vector<std::string>{"fmt::fmt"});
    const auto* curl = dep(*draft, "curl");
    REQUIRE(curl != nullptr);
    CHECK(!curl->default_features);
    CHECK(curl->features == std::vector<std::string>{"ssl", "http2"});
    CHECK_EQ(curl->package, std::string{"CURL"});
    REQUIRE(dep(*draft, "gtest") != nullptr);
    CHECK(dep(*draft, "gtest")->dev); // a test framework
    CHECK_EQ(dep(*draft, "wil")->platform, std::optional<std::string>{"cfg(windows)"});
    CHECK(dep(*draft, "openssl")->comments.front().find("version>=3.0.2#1") != std::string::npos);
    CHECK(dep(*draft, "qtbase") == nullptr);
    CHECK(has_note(*draft, "`qtbase` is only for `uwp`"));
    CHECK(dep(*draft, "protobuf") == nullptr);
    CHECK(has_note(*draft, "host tool"));
    CHECK(dep(*draft, "boost-asio")->targets == std::vector<std::string>{"Boost::asio"});
    CHECK(dep(*draft, "my-port")->comments.front().starts_with("TODO"));
    CHECK(has_note(*draft, "builtin-baseline"));

    CHECK_ERR(importer::from_vcpkg("[1]"));
    CHECK_ERR(importer::from_vcpkg(R"({"dependencies": [{"features": []}]})"));
    CHECK_ERR(importer::from_vcpkg("{"));
}

TEST_CASE("importer: a CMake project's package, flags and targets") {
    TempDir dir;
    (void)fs::create_directories(dir.path / "src");
    (void)fs::create_directories(dir.path / "app");
    (void)fs::create_directories(dir.path / "tools");
    (void)fs::create_directories(dir.path / "tests");
    const auto draft = import_cmake(dir, R"(
cmake_minimum_required(VERSION 3.20)
project(Demo VERSION 1.2 DESCRIPTION "A demo" LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(SOURCES src/a.cpp src/b.cpp)
add_library(demo SHARED ${SOURCES})
target_compile_features(demo PUBLIC cxx_std_20)
target_compile_definitions(demo PUBLIC NAME="${PROJECT_NAME}" PRIVATE -DFAST)
target_compile_options(demo PRIVATE -Wall -O2 -fno-exceptions)
target_include_directories(demo PUBLIC include PRIVATE third_party)
target_link_options(demo PRIVATE -Wl,--as-needed)
add_executable(demo-cli app/main.cpp app/args.cpp)
add_executable(gen tools/gen.cpp tools/extra.cpp)
target_link_libraries(demo-cli PRIVATE demo dl)
add_executable(unit tests/unit.cpp)
add_test(NAME unit COMMAND unit)
function(helper)
  find_package(Ignored)
endfunction()
helper()
)",
                                    {{"src/a.cpp", ""}, {"app/main.cpp", ""}, {"tools/gen.cpp", ""}});
    REQUIRE_OK(draft);
    CHECK_EQ(draft->name, std::optional<std::string>{"Demo"});
    CHECK_EQ(draft->version, std::optional<std::string>{"1.2.0"});
    CHECK_EQ(draft->description, std::optional<std::string>{"A demo"});
    CHECK(draft->language == Language::Cxx);
    CHECK_EQ(draft->standard, std::optional{20}); // the newest asked for
    CHECK_EQ(draft->lib_kind, std::optional<std::string>{"shared"});
    CHECK(draft->defines == std::vector<std::string>{"NAME=\"Demo\"", "FAST"});
    CHECK(draft->flags == std::vector<std::string>{"-fno-exceptions"});
    CHECK(draft->link_flags == std::vector<std::string>{"-Wl,--as-needed"});
    CHECK(draft->link_libraries == std::vector<std::string>{"dl"});
    CHECK(draft->include_dirs == std::vector<std::string>{"third_party"});
    REQUIRE(draft->bins.size() == 2u);
    CHECK_EQ(draft->bins[0].name, std::string{"demo-cli"});
    CHECK_EQ(draft->bins[0].path, std::string{"app/main.cpp"});
    CHECK_EQ(draft->bins[1].path, std::string{"tools/gen.cpp"});
    CHECK(has_note(*draft, "`tools/extra.cpp`, a source of `gen`, would not be built"));
    CHECK(has_note(*draft, "warning flags"));
    CHECK(has_note(*draft, "optimization and debug flags"));
    CHECK(has_note(*draft, "`helper(...)` is a function or macro"));
    CHECK(dep(*draft, "ignored") == nullptr);
    CHECK(!has_note(*draft, "`unit`")); // a test in tests/ is fine

    // What it writes is a manifest cx reads back.
    CHECK_OK(parse_manifest(importer::to_toml(*draft, "fallback"), dir.path));
}

TEST_CASE("importer: CMake dependencies") {
    TempDir dir;
    (void)fs::create_directories(dir.path / "third_party/json");
    (void)fs::write_file(dir.path / "third_party/json/CMakeLists.txt",
                         "project(json)\nadd_library(nlohmann_json INTERFACE)\n");
    const auto draft = import_cmake(dir, R"(
project(app)
include(FetchContent)
FetchContent_Declare(fmt GIT_REPOSITORY https://github.com/fmtlib/fmt.git GIT_TAG 11.2.0)
FetchContent_Declare(spdlog URL https://github.com/gabime/spdlog/archive/refs/tags/v1.15.3.tar.gz)
FetchContent_Declare(pinned GIT_REPOSITORY https://example.com/pinned.git GIT_TAG 0123456789abcdef0123456789abcdef01234567)
FetchContent_Declare(tarball URL https://example.com/x.tar.gz)
set(SPDLOG_FMT_EXTERNAL ON CACHE BOOL "" FORCE)
CPMAddPackage("gh:CLIUtils/CLI11@2.4.2")
CPMAddPackage(NAME expected GITHUB_REPOSITORY TartanLlama/expected GIT_TAG v1.1.0 OPTIONS "EXPECTED_BUILD_TESTS OFF")
find_package(Boost 1.80 REQUIRED COMPONENTS filesystem system)
find_package(Qt6 REQUIRED Core Widgets)
find_package(Threads)
add_subdirectory(third_party/json)
add_executable(app src/main.cpp)
target_link_libraries(app PRIVATE fmt::fmt spdlog::spdlog Boost::filesystem Threads::Threads nlohmann_json Unknown::thing)
if(WIN32)
  find_package(WIL CONFIG REQUIRED)
  target_link_libraries(app PRIVATE ws2_32 WIL::WIL)
elseif(APPLE)
  find_package(Cocoa)
endif()
if(NOT WIN32)
  find_package(X11)
else()
  find_package(WinOnly)
endif()
if(SOME_OPTION)
  find_package(Maybe)
endif()
if(BUILD_TESTING)
  find_package(Catch2 3 REQUIRED)
  add_executable(tests tests/main.cpp)
  target_link_libraries(tests PRIVATE Catch2::Catch2WithMain)
endif()
)");
    REQUIRE_OK(draft);
    const auto* fmt = dep(*draft, "fmt");
    REQUIRE(fmt != nullptr);
    CHECK(fmt->source == DependencyDraft::Source::Git);
    CHECK_EQ(fmt->url, std::string{"https://github.com/fmtlib/fmt.git"});
    CHECK_EQ(fmt->tag, std::optional<std::string>{"11.2.0"});
    CHECK(fmt->targets == std::vector<std::string>{"fmt::fmt"});
    const auto* spdlog = dep(*draft, "spdlog");
    REQUIRE(spdlog != nullptr);
    CHECK_EQ(spdlog->url, std::string{"https://github.com/gabime/spdlog"});
    CHECK_EQ(spdlog->tag, std::optional<std::string>{"v1.15.3"});
    CHECK(spdlog->options == std::vector<std::string>{"SPDLOG_FMT_EXTERNAL=ON"});
    CHECK_EQ(dep(*draft, "pinned")->rev, std::optional<std::string>{"0123456789abcdef0123456789abcdef01234567"});
    CHECK(dep(*draft, "tarball") == nullptr);
    CHECK(has_note(*draft, "cx fetches dependencies with git"));
    const auto* cli11 = dep(*draft, "cli11");
    REQUIRE(cli11 != nullptr);
    CHECK_EQ(cli11->url, std::string{"https://github.com/CLIUtils/CLI11"});
    CHECK_EQ(cli11->tag, std::optional<std::string>{"v2.4.2"});
    const auto* expected = dep(*draft, "expected");
    REQUIRE(expected != nullptr);
    CHECK_EQ(expected->tag, std::optional<std::string>{"v1.1.0"});
    CHECK(expected->options == std::vector<std::string>{"EXPECTED_BUILD_TESTS=OFF"});
    const auto* boost = dep(*draft, "boost");
    REQUIRE(boost != nullptr);
    CHECK(boost->source == DependencyDraft::Source::System);
    CHECK_EQ(boost->package, std::string{"Boost"});
    CHECK_EQ(boost->version, std::optional<std::string>{"1.80"});
    CHECK(boost->components == std::vector<std::string>{"filesystem", "system"});
    CHECK(boost->targets == std::vector<std::string>{"Boost::filesystem"});
    CHECK(dep(*draft, "qt6")->components == std::vector<std::string>{"Core", "Widgets"});
    CHECK(dep(*draft, "threads")->targets == std::vector<std::string>{"Threads::Threads"});
    const auto* json = dep(*draft, "json");
    REQUIRE(json != nullptr);
    CHECK(json->source == DependencyDraft::Source::Path);
    CHECK_EQ(json->url, std::string{"third_party/json"});
    CHECK(json->targets == std::vector<std::string>{"nlohmann_json"});
    CHECK(has_note(*draft, "links `Unknown::thing`"));
    // Platforms: if(WIN32) and the else of if(NOT WIN32); elseif() is not understood.
    CHECK_EQ(dep(*draft, "wil")->platform, std::optional<std::string>{"cfg(windows)"});
    CHECK(dep(*draft, "wil")->targets == std::vector<std::string>{"WIL::WIL"});
    CHECK(!std::ranges::contains(draft->link_libraries, std::string{"ws2_32"})); // not on every platform
    CHECK(has_note(*draft, "`ws2_32` is only linked for `cfg(windows)`"));
    CHECK(dep(*draft, "cocoa") == nullptr);
    CHECK(has_note(*draft, "`find_package(Cocoa)` inside `if(elseif APPLE)`"));
    CHECK_EQ(dep(*draft, "x11")->platform, std::optional<std::string>{"cfg(not(windows))"});
    CHECK_EQ(dep(*draft, "winonly")->platform, std::optional<std::string>{"cfg(windows)"});
    CHECK(dep(*draft, "maybe") == nullptr);
    CHECK(has_note(*draft, "inside `if(SOME_OPTION)`"));
    // Test-only: a dev-dependency.
    REQUIRE(dep(*draft, "catch2") != nullptr);
    CHECK(dep(*draft, "catch2")->dev);
    CHECK(!dep(*draft, "fmt")->dev);

    const auto text = importer::to_toml(*draft, "fallback");
    CHECK(text.find("[dev-dependencies]\ncatch2 = { system = \"Catch2\", version = \"3\"") != std::string::npos);
    CHECK(text.find("[target.\"cfg(windows)\".dependencies]\nwil = ") != std::string::npos);
    CHECK_OK(parse_manifest(text, dir.path));
}

TEST_CASE("importer: pkg_check_modules becomes a pkg-config dependency (roadmap 46)") {
    TempDir dir;
    const auto draft = import_cmake(dir, R"(
project(app C)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk4>=4.10)
pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng16)
pkg_check_modules(OLD REQUIRED zlib)
pkg_check_modules(MANY REQUIRED IMPORTED_TARGET a b)
pkg_search_module(SSL REQUIRED IMPORTED_TARGET openssl libssl)
add_executable(app src/main.c)
target_link_libraries(app PRIVATE PkgConfig::GTK PkgConfig::PNG ${OLD_LIBRARIES})
)",
                                    {{"src/main.c", "int main(void) { return 0; }\n"}});
    REQUIRE_OK(draft);
    // cx finds pkg-config itself: no dependency for it.
    CHECK(dep(*draft, "pkgconfig") == nullptr);
    const auto* gtk = dep(*draft, "gtk4");
    REQUIRE(gtk != nullptr);
    CHECK_EQ(gtk->pkg_config, std::optional<std::string>{"gtk4"});
    CHECK_EQ(gtk->version, std::optional<std::string>{">=4.10"});
    CHECK(gtk->targets.empty());
    REQUIRE(dep(*draft, "libpng16") != nullptr);
    // Without IMPORTED_TARGET it is still a dependency, with a note about the variables.
    REQUIRE(dep(*draft, "zlib") != nullptr);
    CHECK(has_note(*draft, "has no IMPORTED_TARGET"));
    CHECK(has_note(*draft, "`pkg_check_modules(MANY ...)` was not imported"));
    CHECK(has_note(*draft, "`pkg_search_module(SSL ...)` was not imported"));
    CHECK(!has_note(*draft, "links `PkgConfig::GTK`"));

    const auto text = importer::to_toml(*draft, "fallback");
    CHECK(text.find("gtk4 = { system = true, pkg-config = \"gtk4\", version = \">=4.10\" }") != std::string::npos);
    CHECK(text.find("libpng16 = { system = true, pkg-config = \"libpng16\" }") != std::string::npos);
    const auto manifest = parse_manifest(text, dir.path);
    REQUIRE_OK(manifest);
    const auto it = std::ranges::find(manifest->dependencies, std::string{"gtk4"}, &Dependency::name);
    REQUIRE(it != manifest->dependencies.end());
    CHECK_EQ(it->system.pkg_config, std::optional<std::string>{"gtk4"});
}

TEST_CASE("importer: sources outside cx's layout are reported") {
    TempDir dir;
    const auto draft = import_cmake(dir, R"(
project(odd LANGUAGES C)
set(CMAKE_C_STANDARD 11)
file(GLOB LIB_SOURCES lib/*.c)
add_library(odd ${LIB_SOURCES} lib/extra.c)
add_library(second src/second.c)
add_executable(odd src/main.c)
add_executable(other src/main.c)
add_executable(check test/check.c)
add_test(NAME check COMMAND check)
target_include_directories(odd PUBLIC inc)
)");
    REQUIRE_OK(draft);
    CHECK(draft->language == Language::C);
    CHECK_EQ(draft->standard, std::optional{11});
    CHECK(draft->bins.empty()); // `odd` is src/main.c by convention
    CHECK(has_note(*draft, "`lib/extra.c`, a source of library `odd`, is not under src/"));
    CHECK(has_note(*draft, "takes its sources from `lib/*.c`"));
    CHECK(has_note(*draft, "became one library"));
    CHECK(has_note(*draft, "`other` builds src/main.c"));
    CHECK(has_note(*draft, "`test/check.c` is not under tests/"));
    CHECK(has_note(*draft, "the public headers are in `inc/`"));
    const auto text = importer::to_toml(*draft, "fallback");
    CHECK(text.find("language = \"c\"\nstandard = 11") != std::string::npos);
    CHECK_OK(parse_manifest(text, dir.path));
}

TEST_CASE("importer: merging CMake and vcpkg.json") {
    TempDir dir;
    auto cmake = import_cmake(dir, R"(
project(app VERSION 2.0.0)
find_package(fmt CONFIG REQUIRED)
find_package(ZLIB 1.2 REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(Threads REQUIRED)
add_executable(app src/main.cpp)
target_link_libraries(app PRIVATE fmt::fmt ZLIB::ZLIB unofficial::sqlite3::sqlite3 Threads::Threads)
)");
    REQUIRE_OK(cmake);
    auto vcpkg = importer::from_vcpkg(R"({"name": "other", "version": "9.9.9", "license": "MIT",
                                          "dependencies": ["fmt", "zlib", "sqlite3", "cli11"]})");
    REQUIRE_OK(vcpkg);
    // Order doesn't matter: CMake's package and links come first.
    const auto draft = importer::merge({std::move(*vcpkg), std::move(*cmake)});
    CHECK_EQ(draft.name, std::optional<std::string>{"app"});
    CHECK_EQ(draft.version, std::optional<std::string>{"2.0.0"});
    CHECK_EQ(draft.license, std::optional<std::string>{"MIT"}); // only vcpkg.json says
    const auto* zlib = dep(draft, "zlib");
    REQUIRE(zlib != nullptr);
    CHECK(zlib->source == DependencyDraft::Source::Vcpkg);
    CHECK_EQ(zlib->package, std::string{"ZLIB"});
    CHECK(!zlib->version);
    const auto* sqlite = dep(draft, "unofficial-sqlite3");
    REQUIRE(sqlite != nullptr);
    CHECK(sqlite->source == DependencyDraft::Source::Vcpkg);
    CHECK_EQ(sqlite->port, std::string{"sqlite3"});
    CHECK(dep(draft, "threads")->source == DependencyDraft::Source::System);
    CHECK(dep(draft, "cli11") != nullptr); // only in vcpkg.json
    CHECK_EQ(std::ranges::count(draft.dependencies, std::string{"fmt"}, &DependencyDraft::name), 1);

    const auto text = importer::to_toml(draft, "fallback", Author{.name = "Ada", .email = std::nullopt});
    CHECK(text.find("unofficial-sqlite3 = { vcpkg = \"sqlite3\"") != std::string::npos);
    CHECK(text.find("authors = [") != std::string::npos);
    const auto manifest = parse_manifest(text, dir.path);
    REQUIRE_OK(manifest);
    CHECK_EQ(manifest->name, std::string{"app"});
}

TEST_CASE("importer: names and versions cx can't take") {
    TempDir dir;
    const auto draft = import_cmake(dir, "project(\"2fast!\" VERSION 1.2.3.4.5)\n");
    REQUIRE_OK(draft);
    CHECK(has_note(*draft, "is not a version cx can use"));
    const auto text = importer::to_toml(*draft, "fallback");
    CHECK(text.find("name = \"fast\"") != std::string::npos);
    CHECK(text.find("version = \"0.1.0\"") != std::string::npos);
    CHECK_OK(parse_manifest(text, dir.path));
    // Nothing usable at all: the fallback name.
    const auto empty = importer::to_toml(importer::Draft{}, "fallback");
    CHECK(empty.find("name = \"fallback\"") != std::string::npos);
    CHECK_OK(parse_manifest(empty, dir.path));
    CHECK_ERR(importer::from_cmake(dir.path / "missing" / "CMakeLists.txt", dir.path));
}
