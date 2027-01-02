/**
 * @file test_index_tools.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for maintaining an index: the YAML reader, vcpkg ports, Conan recipes, bumping, checks and the site.
 */
#include "test.hpp"

#include "cx/commands/index_tools.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/yaml.hpp"
#include "cx/registry/checks.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/index_import.hpp"
#include "cx/registry/outside.hpp"
#include "cx/registry/site.hpp"
#include "cx/registry/source_scan.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <vector>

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

    void write(const std::string& file, std::string_view text) const { (void)fs::write_file(path / file, text); }
};

bool noted(const registry::Recipe& recipe, std::string_view text) {
    return std::ranges::any_of(recipe.notes, [&](const std::string& n) { return n.contains(text); });
}

std::string yaml_text(std::string_view text) {
    const auto value = yaml::parse(text);
    return value ? value->dump() : "error: " + value.error().message();
}

} // namespace

TEST_CASE("yaml: the forms recipes use") {
    CHECK_EQ(yaml_text("a: 1.10\nb: \"x # y\" # comment\nc:\n"), std::string{R"({"a":"1.10","b":"x # y","c":null})"});
    CHECK_EQ(yaml_text("---\nk:\n- a\n- b: 1\n  c: 2\n-\n  - d\nlast: it's\n"),
             std::string{R"({"k":["a",{"b":"1","c":"2"},["d"]],"last":"it's"})"});
    CHECK_EQ(yaml_text("url: https://x.org/a.tar.gz\n'q''s': [a, \"b, c\", {d: e}]\n"),
             std::string{R"({"url":"https://x.org/a.tar.gz","q's":["a","b, c",{"d":"e"}]})"});
    CHECK_EQ(yaml_text("a: one\n  two\nb: \"one\n  two\"\nc: |\n  x\n   y\n\nd: >-\n  x\n  y\n"),
             std::string{R"({"a":"one two","b":"one two","c":"x\n y\n","d":"x y"})"});
    CHECK_EQ(yaml_text(""), std::string{"null"});
}

TEST_CASE("yaml: what it doesn't support is an error with its line") {
    for (const auto& [text, message] :
         std::map<std::string, std::string>{{"a: 1\nb: *x\n", "line 2: anchors"},
                                            {"a: 1\n   b: 2\n", "line 2: a value can't have keys"},
                                            {"a: \"x\n", "line 1: a quoted value isn't closed"},
                                            {"a: [1, 2\n", "line 1: a `[...]`"},
                                            {"a: 1\n---\nb: 2\n", "line 2: "},
                                            {"a:\n  b: 1\n c: 2\n", "line 3: unexpected indentation"}}) {
        CHECK(yaml_text(text).contains(message));
    }
    CHECK(yaml_text(std::string(400, '[')).contains("levels deep"));
    std::string nested;
    for (int i = 0; i < 400; ++i) {
        nested += "- ";
    }
    CHECK(yaml_text(nested + "x").contains("levels deep"));
}

TEST_CASE("signing: SHA-512 in hex") {
    CHECK(signing::sha512_hex("abc").starts_with("ddaf35a193617abacc417349ae204131"));
    CHECK_EQ(signing::sha512_hex("").size(), 128U);
}

TEST_CASE("index import: a vcpkg port with patches, options and dependencies") {
    const TempDir dir;
    dir.write("ports/fmt/vcpkg.json", R"({"name": "fmt", "version": "11.0.2", "port-version": 1,
        "description": ["Formatting", "more"], "license": "MIT",
        "supports": "!uwp",
        "dependencies": [{"name": "vcpkg-cmake", "host": true}, "zlib", "opengl",
                         {"name": "winlib", "platform": "windows"}, {"name": "odd", "platform": "uwp"}],
        "features": {"extra": {"description": "x"}}})");
    dir.write("ports/fmt/portfile.cmake", R"(
set(TAG "v${VERSION}")
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO fmtlib/fmt
    REF "${TAG}"
    SHA512 ABCDEF
    HEAD_REF master
    PATCHES
        fix.patch
        ${MAYBE}
)
file(COPY "${CMAKE_CURRENT_LIST_DIR}/extra.cmake" DESTINATION "${SOURCE_PATH}/cmake")
vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS FEATURES extra FMT_EXTRA)
if(VCPKG_TARGET_IS_WINDOWS)
    vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt" "a" "b")
endif()
vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DFMT_TEST=OFF
        -DFMT_DOC:BOOL=OFF
        -DFMT_PATH=${CURRENT_INSTALLED_DIR}
        ${FEATURE_OPTIONS}
)
vcpkg_cmake_install()
vcpkg_fixup_pkgconfig()
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
)");
    dir.write("ports/fmt/fix.patch", "x");
    dir.write("ports/fmt/extra.cmake", "x");
    dir.write("ports/fmt/usage", "The package fmt provides CMake targets:\n\n    find_package(fmt CONFIG REQUIRED)\n"
                                 "    target_link_libraries(main PRIVATE fmt::fmt)\n\n    # Or\n"
                                 "    target_link_libraries(main PRIVATE fmt::fmt-header-only)\n");
    dir.write("ports/zlib/vcpkg.json", R"({"name": "zlib", "version": "1.3.1"})");
    dir.write("ports/opengl/vcpkg.json", R"({"name": "opengl", "version-date": "2022-12-04"})");
    dir.write("ports/opengl/portfile.cmake", "set(VCPKG_POLICY_EMPTY_PACKAGE enabled)\n");

    // The checkout and its ports/ directory both work.
    const auto recipe = registry::from_vcpkg_port(dir.path, "fmt");
    REQUIRE_OK(recipe);
    CHECK_EQ(recipe->urls, std::vector<std::string>{"https://github.com/fmtlib/fmt/archive/v11.0.2.tar.gz"});
    CHECK_EQ(recipe->sha512, std::string{"abcdef"});
    CHECK_EQ(recipe->entry.version.to_string(), std::string{"11.0.2"});
    CHECK_EQ(recipe->entry.description, std::optional<std::string>{"Formatting"});
    CHECK_EQ(recipe->entry.license, std::optional<std::string>{"MIT"});
    CHECK_EQ(recipe->entry.targets, std::vector<std::string>{"fmt::fmt"});
    CHECK_EQ(recipe->entry.options, (std::map<std::string, std::string>{{"FMT_DOC", "OFF"}, {"FMT_TEST", "OFF"}}));
    CHECK_EQ(recipe->patches.size(), 1U);
    REQUIRE(recipe->files.size() == 1);
    CHECK_EQ(recipe->files[0].second, std::string{"cmake/extra.cmake"});
    REQUIRE(recipe->entry.dependencies.size() == 2);
    CHECK_EQ(recipe->entry.dependencies[0].requirement, std::string{"^1.3.1"});
    CHECK_EQ(recipe->entry.dependencies[1].name, std::string{"winlib"});
    CHECK_EQ(recipe->entry.dependencies[1].platform, std::optional<std::string>{"cfg(windows)"});
    for (std::string_view text :
         {"`${MAYBE}`", "`vcpkg_replace_string` only runs under a condition", "FMT_PATH",
          "`opengl` is a library of the system", "`odd` is only for `uwp`", "`extra`", "`!uwp`"}) {
        CHECK(noted(*recipe, text));
    }
    CHECK(!noted(*recipe, "FEATURE_OPTIONS"));

    const auto system = registry::from_vcpkg_port(dir.path / "ports", "opengl");
    REQUIRE_OK(system);
    CHECK(system->system);
    CHECK_ERR(registry::from_vcpkg_port(dir.path, "missing"));
}

TEST_CASE("index import: vcpkg archives by URL, dates as versions, and formats cx can't unpack") {
    const TempDir dir;
    dir.write("a/vcpkg.json", R"({"name": "a", "version-date": "2024-01-05", "license": null})");
    dir.write("a/portfile.cmake", R"(
string(REPLACE "-" "_" NAME "${VERSION}")
vcpkg_download_distfile(ARCHIVE
    URLS "https://a.org/a-${NAME}.tar.gz" "https://b.org/a-${NAME}.tar.gz"
    FILENAME "a.tar.gz" SHA512 12)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")
vcpkg_configure_make(SOURCE_PATH "${SOURCE_PATH}")
)");
    const auto recipe = registry::from_vcpkg_port(dir.path, "a");
    REQUIRE_OK(recipe);
    CHECK_EQ(recipe->entry.version.to_string(), std::string{"2024.1.5"});
    CHECK_EQ(recipe->entry.upstream_version, std::string{"2024-01-05"});
    CHECK_EQ(recipe->urls,
             (std::vector<std::string>{"https://a.org/a-2024_01_05.tar.gz", "https://b.org/a-2024_01_05.tar.gz"}));
    CHECK(noted(*recipe, "doesn't build with CMake"));

    dir.write("b/vcpkg.json", R"({"name": "b", "version": "1.0"})");
    dir.write("b/portfile.cmake", R"(vcpkg_download_distfile(A URLS https://b.org/b-1.0.tar.xz FILENAME b SHA512 12)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${A}"))");
    const auto xz = registry::from_vcpkg_port(dir.path, "b");
    REQUIRE(!xz.has_value());
    CHECK(xz.error().message().contains("cx only unpacks `.tar.gz` and `.zip`"));
}

TEST_CASE("index import: a Conan recipe") {
    const TempDir dir;
    dir.write("recipes/png/config.yml", "versions:\n  \"1.6.9\":\n    folder: all\n  \"1.6.40\":\n    folder: all\n"
                                        "  \"cci.2020\":\n    folder: all\n");
    dir.write("recipes/png/all/conandata.yml", R"(sources:
  "1.6.40":
    url: ["https://a.org/png-1.6.40.tar.xz", "https://a.org/png-1.6.40.tar.gz"]
    sha256: "AA"
  "1.6.9":
    - url: "https://a.org/png-1.6.9.tar.gz"
      sha256: "bb"
patches:
  "1.6.40":
    - patch_file: "patches/one.patch"
      patch_description: "one: a fix"
    - patch_file: "patches/gone.patch"
)");
    dir.write("recipes/png/all/patches/one.patch", "x");
    dir.write("recipes/png/all/conanfile.py", R"(from conan import ConanFile

class PngConan(ConanFile):
    name = "png"
    description = ("A PNG "
                   "library")
    license = "libpng-2.0"

    def requirements(self):
        self.requires("zlib/[>=1.2.11 <2]")
        self.requires("fmt/10.2.1", transitive_headers=True)
        if self.options.extra:
            self.requires("extra/1.0.0")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.variables["PNG_TESTS"] = False
        tc.variables["PNG_SHARED"] = self.options.shared
        tc.cache_variables["PNG_LEVEL"] = "2"

    def package_info(self):
        self.cpp_info.set_property("cmake_target_name", "PNG::PNG")
)");
    const auto recipe = registry::from_conan_recipe(dir.path, "png");
    REQUIRE_OK(recipe);
    CHECK_EQ(recipe->entry.version.to_string(), std::string{"1.6.40"});
    CHECK_EQ(recipe->urls, std::vector<std::string>{"https://a.org/png-1.6.40.tar.gz"});
    CHECK_EQ(recipe->sha256, std::string{"aa"});
    CHECK_EQ(recipe->entry.description, std::optional<std::string>{"A PNG library"});
    CHECK_EQ(recipe->entry.license, std::optional<std::string>{"libpng-2.0"});
    CHECK_EQ(recipe->entry.targets, std::vector<std::string>{"PNG::PNG"});
    CHECK_EQ(recipe->entry.options, (std::map<std::string, std::string>{{"PNG_LEVEL", "2"}, {"PNG_TESTS", "OFF"}}));
    CHECK_EQ(recipe->patches.size(), 1U);
    REQUIRE(recipe->entry.dependencies.size() == 2);
    CHECK_EQ(recipe->entry.dependencies[0].requirement, std::string{">=1.2.11, <2"});
    CHECK_EQ(recipe->entry.dependencies[1].requirement, std::string{"^10.2.1"});
    CHECK(noted(*recipe, "`extra/1.0.0` is only required under a condition"));
    CHECK(noted(*recipe, "`PNG_SHARED`"));
    const auto old = registry::from_conan_recipe(dir.path / "recipes", "png", "1.6.9");
    REQUIRE_OK(old);
    CHECK_EQ(old->sha256, std::string{"bb"});
    CHECK_ERR(registry::from_conan_recipe(dir.path, "png", "2.0"));
    CHECK(!registry::conan_requirement("[>=1 <2 || >3]"));
}

TEST_CASE("index bump: tags and URLs") {
    using index_tools::replace_version;
    using index_tools::upstream_pattern;
    const auto archive = upstream_pattern("https://github.com/fmtlib/fmt/archive/refs/tags/v11.0.2.tar.gz", "11.0.2");
    CHECK_EQ(archive.repository, std::optional<std::string>{"https://github.com/fmtlib/fmt"});
    CHECK_EQ(archive.tag_prefix, std::string{"v"});
    const auto release = upstream_pattern("https://github.com/a/b/releases/download/b-1.2-final/b-1.2.zip", "1.2");
    CHECK_EQ(release.tag_prefix, std::string{"b-"});
    CHECK_EQ(release.tag_suffix, std::string{"-final"});
    CHECK_EQ(upstream_pattern("https://gitlab.com/g/s/p/-/archive/3.1/p-3.1.tar.gz", "3.1").repository,
             std::optional<std::string>{"https://gitlab.com/g/s/p"});
    CHECK(!upstream_pattern("https://github.com/a/b/archive/0123abc.tar.gz", "1.2").repository);
    CHECK(!upstream_pattern("https://a.org/b-1.2.tar.gz", "1.2").repository);

    const auto tags = "1\trefs/tags/v11.0.2\n2\trefs/tags/v11.1.4\n3\trefs/tags/v12.0.0-rc1\n4\trefs/tags/12.0.0\n"
                      "5\trefs/tags/v9.9.9\n6\trefs/tags/v11.10.0\n7\trefs/tags/vnext\n";
    const auto v = [](std::string_view text) { return *Version::parse(text); };
    CHECK_EQ(index_tools::newest_tag(tags, archive, v("11.0.2")), std::optional<std::string>{"11.10.0"});
    CHECK(!index_tools::newest_tag(tags, archive, v("11.10.0")));

    CHECK_EQ(replace_version("https://a.org/v1.2.0/boost_1_2_0-11.2.0.tar.gz", "1.2.0", "1.10.0"),
             std::optional<std::string>{"https://a.org/v1.10.0/boost_1_10_0-11.2.0.tar.gz"});
    CHECK(!replace_version("https://a.org/latest.tar.gz", "1.2.0", "1.3.0"));
}

TEST_CASE("index check: the header to include") {
    using registry::main_header;
    const auto header = [](const std::vector<std::string>& files, std::string_view name) {
        return main_header(files, name).value_or("");
    };
    CHECK_EQ(header({"zconf.h", "zlib.h"}, "zlib"), std::string{"zlib.h"});
    CHECK_EQ(header({"spdlog/async.h", "spdlog/spdlog.h"}, "spdlog"), std::string{"spdlog/spdlog.h"});
    CHECK_EQ(header({"png.h", "pngconf.h"}, "libpng"), std::string{"png.h"});
    CHECK_EQ(header({"nlohmann/json.hpp", "one.hpp"}, "nlohmann-json"), std::string{"one.hpp"});
    CHECK_EQ(header({"a/x.h", "a/y.h"}, "fmt"), std::string{});
}

TEST_CASE("index lint: fields, dependencies, names and overlays") {
    TempDir dir;
    const auto good = std::string{"[[version]]\nversion = \"1.0.0\"\ndescription = \"A\"\nlicense = \"MIT\"\n"
                                  "build = \"cmake\"\nchecksum = \"sha256:"} +
                      std::string(64, '0') + "\"\npublished = \"2026-01-01T00:00:00Z\"\ntargets = [\"a::a\"]\n";
    REQUIRE_OK(fs::write_file(dir.path / registry::index_path("alpha"), good));
    auto problems = index_tools::lint(dir.path, std::nullopt);
    REQUIRE_OK(problems);
    CHECK(problems->empty());
    const auto rules = [&](const std::string& name, const std::string& text) {
        CHECK(fs::write_file(dir.path / registry::index_path(name), text).has_value());
        std::string out;
        if (const auto found = index_tools::lint(dir.path, std::nullopt)) {
            for (const auto& problem : *found) {
                out += (out.empty() ? "" : " ") + problem.rule;
            }
        }
        CHECK(fs::remove_file(dir.path / registry::index_path(name)).has_value());
        return out;
    };
    CHECK_EQ(rules("beta", "[[version]]\nversion = \"1.0.0\"\nbuild = \"cmake\"\n"),
             std::string{"no-description no-license no-targets no-published bad-checksum"});
    CHECK_EQ(rules("beta", "# TODO: look at this\n" + good), std::string{"todo"});
    CHECK_EQ(rules("beta", good + "link-all = false\n"), std::string{"no-reason"});
    CHECK_EQ(rules("beta", good + "link-all = false # the program defines its storage\n"), std::string{});
    CHECK_EQ(rules("al-pha", good), std::string{"similar-name"});
    CHECK_EQ(rules("beta", good + "url = \"https://github.com/a/b/archive/refs/heads/main.tar.gz\"\n"),
             std::string{"moving-archive"});
    CHECK_EQ(rules("beta", good + "[version.dependencies]\nalpha = \"^1\"\ngamma = \"^1\"\n"),
             std::string{"unknown-dependency"});
    CHECK_EQ(rules("beta", good + "[version.overlay]\n\"CMakeLists.txt\" = \"sha256:00\"\n"),
             std::string{"missing-overlay"});
    CHECK_EQ(rules("beta", "[[version]]\nversion = \"1.0.0\"\nyanked = true\n"), std::string{});
}

TEST_CASE("index site: advisories of the listed versions") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "index" / registry::index_path("alpha"),
                              "[[version]]\nversion = \"1.0.0\"\n[[version]]\nversion = \"1.2.0\"\n"));
    REQUIRE_OK(fs::write_file(dir.path / "db" / "alpha" / "CX-2026-0001.toml",
                              "[advisory]\nid = \"CX-2026-0001\"\npackage = \"alpha\"\ntitle = \"<bad>\"\n"
                              "url = \"javascript:alert(1)\"\n[versions]\naffected = [\"<1.2.0\"]\n"));
    REQUIRE_OK(index_tools::site({.index = dir.path / "index",
                                  .out = dir.path / "out",
                                  .base_url = "",
                                  .title = "t",
                                  .advisories = dir.path / "db"}));
    const auto page = fs::read_file(dir.path / "out" / "packages" / "alpha" / "index.html");
    REQUIRE_OK(page);
    CHECK(page->contains("CX-2026-0001: &lt;bad&gt; <span class=\"dim\">(affects 1.0.0)"));
    CHECK(!page->contains("javascript:"));
}

TEST_CASE("index site: packages of Conan, vcpkg and xmake") {
    const TempDir dir;
    const auto& root = dir.path;
    const auto port = [&](const std::string& name, const std::string& json, const std::string& portfile) {
        REQUIRE_OK(fs::write_file(root / "vcpkg" / "ports" / name / "vcpkg.json", json));
        REQUIRE_OK(fs::write_file(root / "vcpkg" / "ports" / name / "portfile.cmake", portfile));
    };
    const auto recipe = [&](const std::string& name, const std::string& version, const std::string& code) {
        REQUIRE_OK(fs::write_file(
            root / "conan" / "recipes" / name / "config.yml",
            std::format("versions:\n  \"0.9\":\n    folder: all\n  \"{}\":\n    folder: all\n", version)));
        REQUIRE_OK(
            fs::write_file(root / "conan" / "recipes" / name / "all" / "conanfile.py", "class R(ConanFile):\n" + code));
    };
    const auto lua = [&](const std::string& name, const std::string& code) {
        REQUIRE_OK(fs::write_file(root / "xmake" / "packages" / name.substr(0, 1) / name / "xmake.lua", code));
    };
    // The index's own `alpha`: found by its repository, by same.toml, and not by its name alone.
    port("alpha", R"({"name": "alpha", "version": "2.0", "homepage": "https://alpha.org"})",
         "vcpkg_from_github(\r\n    OUT_SOURCE_PATH SRC\r\n    REPO Team/Alpha\r\n    REF v2\r\n)\r\n");
    recipe("libalpha", "2.1", "    homepage = \"https://alpha.example\"\n");
    lua("alpha", "package(\"alpha\")\n    set_homepage(\"https://other.org\")\n    add_versions(\"v1.0\", \"00\")\n");
    // One library in all three, whatever they call the version.
    port("7zip",
         R"({"name": "7zip", "version-string": "24", "description": ["Zips", "more"], "homepage": "http://7.org/"})",
         "");
    recipe("7zip", "1.1.1-w",
           "    description = (\"Packs\"\n                   \" files\")\n    homepage = \"https://www.7.org\"\n"
           "    def package_info(self):\n        x = \"cmake_target_name\"\n");
    lua("7zip", "package(\"7zip\")\n    set_homepage(\"https://7.org\")\n    add_versions(\"git:2.0-rc1\", \"0\")\n"
                "    add_versions(\"1.0\", \"0\")\n    on_install(function ()\n        io.writefile(\"xmake.lua\", [[\n"
                "    set_kind(\"binary\")\n");
    // No library, and names and links nobody should paste or follow.
    lua("tool", "package(\"tool\")\n    set_kind(\"binary\")\n    add_versions(\"1.0\", \"0\")\n");
    lua("x;rm", "package(\"x\")\n");
    lua("evil", "package(\"evil\")\n    set_homepage(\"javascript:alert(1)\")\n    set_description(\"<b>\")\n"
                "    add_versions(\"1.0;rm -rf\", \"0\")\n");
    REQUIRE_OK(fs::write_file(root / "same.toml", "[alpha]\nconan = \"libalpha\"\n[gone]\nxmake = \"x\"\n"));

    const auto outside = registry::load_outside(root, {{"alpha", {"https://github.com/team/alpha"}}});
    REQUIRE_OK(outside);
    REQUIRE(outside->also.contains("alpha"));
    const auto& also = outside->also.at("alpha");
    REQUIRE(also.size() == 2);
    CHECK_EQ(also[0].name + " " + also[0].version, std::string{"libalpha 2.1"});
    CHECK_EQ(also[1].manager, std::string{"vcpkg"});
    CHECK_EQ(outside->skipped, std::size_t{1});
    CHECK_EQ(outside->notes, std::vector<std::string>{"same.toml: the index has no package `gone`"});
    REQUIRE(outside->packages.size() == 3);
    const auto& zip = outside->packages[0];
    REQUIRE(zip.from.size() == 3);
    CHECK_EQ(zip.description, std::string{"Packs files"});
    CHECK_EQ(zip.from[0].add, std::string{"cx add lib7zip --conan 7zip/1.1.1-w"});
    CHECK_EQ(zip.from[1].add, std::string{"lib7zip = { vcpkg = \"7zip\" }"});
    CHECK_EQ(zip.from[2].add, std::string{"cx add lib7zip --xmake \"7zip 1.0\""});
    CHECK_EQ(outside->packages[1].name, std::string{"alpha"}); // another library
    const auto& evil = outside->packages[2];
    CHECK_EQ(evil.homepage, std::string{});
    CHECK_EQ(evil.from[0].add, std::string{"cx add evil --xmake evil"});

    REQUIRE_OK(fs::write_file(root / "same.toml", "[alpha]\nconan = 1\n"));
    CHECK_ERR(registry::load_outside(root, {}));

    const auto alpha = registry::parse_index_file("[[version]]\nversion = \"1.0.0\"\n", "alpha", "x");
    REQUIRE_OK(alpha);
    const auto files = registry::render_site({.packages = {{.name = "alpha", .versions = *alpha}},
                                              .repository = "https://github.com/o/i",
                                              .outside = *outside});
    CHECK(files.at("packages/alpha/index.html").contains("https://conan.io/center/recipes/libalpha"));
    CHECK(files.at("index.html").contains("data-repository=\"https://github.com/o/i\""));
    CHECK_OK(json::parse(files.at("outside.json")));
}

TEST_CASE("index site: repositories of archives") {
    using registry::repository_of;
    CHECK_EQ(repository_of("https://github.com/fmtlib/fmt/archive/12.tar.gz"),
             std::optional<std::string>{"https://github.com/fmtlib/fmt"});
    CHECK_EQ(repository_of("https://gitlab.com/g/sub/p/-/archive/v1/p.tar.gz"),
             std::optional<std::string>{"https://gitlab.com/g/sub/p"});
    CHECK_EQ(repository_of("https://github.com/a/b.git"), std::optional<std::string>{"https://github.com/a/b"});
    CHECK(!repository_of("https://github.com/a"));
    CHECK(!repository_of("https://zlib.net/a/b/c.tar.gz"));
    CHECK(!repository_of("javascript://github.com/a/b"));
}

TEST_CASE("index site: the start page's news and introduction") {
    const auto package = [](const std::string& name, const std::string& text) {
        return registry::SitePackage{.name = name, .versions = *registry::parse_index_file(text, name, name)};
    };
    const std::string first = "[[version]]\nversion = \"1.0.0\"\npublished = \"2026-01-01T00:00:00Z\"\n";
    const auto start = [](std::vector<registry::SitePackage> packages, bool intro) {
        return registry::render_site({.packages = std::move(packages), .intro = intro}).at("index.html");
    };
    // All at once: nothing is news.
    const auto plain = start({package("a", first), package("b", first)}, false);
    CHECK(!plain.contains("New packages"));
    CHECK(!plain.contains("install.sh"));
    CHECK(!plain.contains("id=\"outside\""));
    const auto page =
        start({package("a", first + "[[version]]\nversion = \"1.1.0\"\npublished = \"2026-03-01T00:00:00Z\"\n"),
               package("b", "[[version]]\nversion = \"1.0.0\"\npublished = \"2026-02-01T00:00:00Z\"\n")},
              true);
    CHECK(page.contains("install.sh"));
    const auto added = page.find("New packages");
    const auto updated = page.find("Recently updated");
    REQUIRE(added != std::string::npos);
    REQUIRE(updated != std::string::npos);
    CHECK(page.find("packages/b/index.html", added) < page.find("packages/a/index.html", added));
    CHECK(!page.substr(updated, page.find("All packages") - updated).contains("packages/b/index.html"));
}

TEST_CASE("index site: the wall has a cube for each package") {
    const auto cubes = [](std::size_t count) {
        registry::Site site;
        for (std::size_t i = 0; i < count; ++i) {
            // The last ones are the newest.
            const auto text =
                std::format("[[version]]\nversion = \"1.0.0\"\npublished = \"{}-01-01T00:00:00Z\"\n", 1980 + (i / 10));
            const auto name = std::format("p{:03}", i);
            site.packages.push_back({.name = name, .versions = *registry::parse_index_file(text, name, name)});
        }
        const auto page = registry::render_site(site).at("index.html");
        std::set<std::string> places;
        std::size_t found = 0;
        for (auto at = page.find("data-name="); at != std::string::npos; at = page.find("data-name=", at + 1)) {
            ++found;
            const auto place = page.find(" x=\"", at);
            places.insert(page.substr(place, page.find("/>", place) - place));
        }
        CHECK_EQ(places.size(), found); // no two in one place
        return std::pair{found, page.contains("data-name=\"p000\"")};
    };
    CHECK(cubes(0) == std::pair{std::size_t{0}, false});
    CHECK(cubes(1) == std::pair{std::size_t{1}, true});
    CHECK(cubes(115) == std::pair{std::size_t{115}, true});
    CHECK(cubes(200) == std::pair{std::size_t{150}, false}); // the latest
}

TEST_CASE("index site: a package's facts") {
    const auto versions = registry::parse_index_file(
        "[[version]]\nversion = \"1.0.0\"\nhomepage = \"https://a.org/\"\nurl = "
        "\"https://github.com/o/a/archive/1.zip\"\n"
        "checksum = \"sha256:00\"\n[version.features]\ndefault = [\"tls\"]\ntls = [\"dep:ssl\"]\n",
        "a", "a");
    REQUIRE_OK(versions);
    CHECK_EQ(versions->front().homepage, std::optional<std::string>{"https://a.org/"});
    CHECK(registry::serialize_index_version(versions->front()).contains("homepage = \"https://a.org/\"\n"));
    const auto page = registry::render_site({.packages = {{.name = "a", .versions = *versions}},
                                             .repository = "https://github.com/o/index"})
                          .at("packages/a/index.html");
    CHECK(page.contains("<a href=\"https://a.org/\">a.org</a>"));
    CHECK(page.contains("<a href=\"https://github.com/o/a\">"));
    CHECK(page.contains("https://github.com/o/index/blob/HEAD/" + registry::index_path("a")));
    CHECK(page.contains("<code>tls</code>: <code>dep:ssl</code>"));
}

TEST_CASE("index: the header of an entry") {
    const auto entry = registry::parse_index_file(
        "[[version]]\nversion = \"1.0.0\"\nheader = \"toml++/toml.hpp\"\n", "a", "a");
    REQUIRE_OK(entry);
    CHECK_EQ(entry->front().header, std::optional<std::string>{"toml++/toml.hpp"});
    CHECK(registry::serialize_index_version(entry->front()).contains("header = \"toml++/toml.hpp\"\n"));
}

TEST_CASE("index: platforms of an entry") {
    registry::IndexVersion entry;
    entry.version = *Version::parse("1.0.0");
    entry.checksum = "sha256:00";
    CHECK(registry::builds_on(entry, cfg::from_triple("x86_64-pc-windows-msvc")));
    entry.platforms = {"cfg(target_os = \"linux\")", "aarch64-apple-darwin"};
    CHECK(!registry::builds_on(entry, cfg::from_triple("x86_64-pc-windows-msvc")));
    CHECK(registry::builds_on(entry, cfg::from_triple("x86_64-unknown-linux-gnu")));
    const auto text = registry::serialize_index_version(entry);
    const auto again = registry::parse_index_file(text, "a", "a");
    REQUIRE_OK(again);
    CHECK_EQ(again->front().platforms, entry.platforms);
    CHECK_ERR(registry::parse_index_file("[[version]]\nversion = \"1.0.0\"\nplatforms = [\"cfg(\"]\n", "a", "a"));
}

TEST_CASE("index: checks.toml keeps the last result per platform") {
    const TempDir dir;
    CHECK(registry::load_checks(dir.path)->empty());
    registry::Check check{.name = "b", .version = "1.0.0", .platform = "linux-x86_64", .ok = false, .checked = 86400};
    CHECK_OK(registry::record_check(dir.path, check));
    check.ok = true;
    CHECK_OK(registry::record_check(dir.path, check));
    CHECK_OK(registry::record_check(dir.path, {.name = "a", .version = "2.0.0", .platform = "x", .ok = true}));
    const auto checks = registry::load_checks(dir.path);
    REQUIRE_OK(checks);
    REQUIRE(checks->size() == 2);
    CHECK_EQ((*checks)[1], check);
    CHECK_ERR(registry::parse_checks("[[check]]\nname = \"a\"\n", "checks.toml"));
}

TEST_CASE("index site: pages, JSON and feed, with everything escaped") {
    const auto versions = registry::parse_index_file(R"([[version]]
version = "1.0.0"
description = "<script>alert('x')</script>"
license = "MIT"
published = "2026-01-02T00:00:00Z"
[[version]]
version = "1.1.0"
yanked = true
)",
                                                     "acme/evil", "x");
    const auto user = registry::parse_index_file("[[version]]\nversion = \"2.0.0\"\n[version.dependencies]\n"
                                                 "\"acme/evil\" = \"^1\"\ngone = \"^2\"\n",
                                                 "user", "x");
    REQUIRE_OK(versions);
    REQUIRE_OK(user);
    registry::Site site{.packages = {{.name = "acme/evil", .versions = *versions, .readme = "a <b> & c"},
                                     {.name = "user", .versions = *user}},
                        .checks = {{"acme/evil", "1.0.0", "linux-x86_64", true, 86400}},
                        .base_url = "https://x.org"};
    const auto files = registry::render_site(site);
    CHECK(files == registry::render_site(site));
    const auto page = files.at("packages/acme/evil/index.html");
    CHECK(!page.contains("<script>alert"));
    CHECK(page.contains("&lt;script&gt;alert(&#39;x&#39;)"));
    CHECK(page.contains("cx add acme/evil"));
    CHECK(page.contains("a &lt;b&gt; &amp; c"));
    CHECK(page.contains("linux-x86_64"));
    CHECK(page.contains("1.1.0 (yanked)"));
    CHECK(page.contains("href=\"../../../packages/user/index.html\""));
    CHECK(files.at("packages/user/index.html").contains("<li>gone <code>^2</code></li>"));
    // The newest version that isn't yanked, as cx search lists it.
    CHECK(files.at("index.json").contains("\"version\": \"1.0.0\""));
    CHECK(files.at("feed.xml").contains("https://x.org/packages/acme/evil/index.html"));
    CHECK(!files.at("feed.xml").contains("2.0.0")); // undated
}
