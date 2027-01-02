/**
 * @file test_source_scan.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for what `cx index import` finds in a package's sources: CMake targets, headers and the license.
 */
#include "test.hpp"

#include "cx/registry/source_scan.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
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

/// The targets in order, and `!` after the first when it stands out.
std::string targets_of(const TempDir& dir, std::string_view package) {
    const auto facts = registry::scan_cmake(dir.path, package);
    std::string out;
    for (const auto& target : facts.targets) {
        out += (out.empty() ? "" : " ") + target.name + (out.empty() && facts.clear ? "!" : "");
    }
    return out;
}

constexpr std::string_view kMit = R"(Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
)";

} // namespace

TEST_CASE("source scan: an alias with a namespace is what users link") {
    const TempDir dir;
    dir.write("CMakeLists.txt", "project(kelp)\nadd_library(kelpcore STATIC a.cpp)\n"
                                "add_library(kelp::kelp ALIAS kelpcore)\nadd_library(kelp_test_helper b.cpp)\n");
    CHECK(targets_of(dir, "kelp").starts_with("kelp::kelp!"));
    const auto facts = registry::scan_cmake(dir.path, "kelp");
    REQUIRE(!facts.targets.empty());
    CHECK_EQ(facts.targets.front().file, std::string{"CMakeLists.txt"});
    CHECK_EQ(facts.targets.front().line, 3);
}

TEST_CASE("source scan: variables, includes and subdirectories are followed, tests and bundled libraries are not") {
    const TempDir dir;
    dir.write("CMakeLists.txt", "project(zlib)\nset(LIB ${PROJECT_NAME}static)\nadd_subdirectory(src)\n"
                                "add_subdirectory(third_party)\nadd_subdirectory(tests)\ninclude(cmake/more.cmake)\n");
    dir.write("src/CMakeLists.txt", "add_library(${LIB} a.c)\n");
    dir.write("third_party/CMakeLists.txt", "add_library(other b.c)\n");
    dir.write("tests/CMakeLists.txt", "add_library(zlib c.c)\n");
    dir.write("cmake/more.cmake", "function(make name)\nadd_library(${name} d.c)\nendfunction()\n");
    CHECK_EQ(targets_of(dir, "zlib"), std::string{"zlibstatic!"});
}

TEST_CASE("source scan: targets that fit equally well are a question") {
    const TempDir dir;
    dir.write("CMakeLists.txt", "project(x)\nadd_library(red a.c)\nadd_library(blue b.c)\n");
    const auto facts = registry::scan_cmake(dir.path, "x");
    CHECK(!facts.clear);
    CHECK_EQ(facts.targets.size(), 2UZ);
}

TEST_CASE("source scan: files that include themselves and endless variables come to an end") {
    const TempDir dir;
    dir.write("CMakeLists.txt",
              "project(x)\nset(A aaaaaaaaaaaaaaaa)\nset(A ${A}${A}${A}${A})\nset(A ${A}${A}${A}${A})\n"
              "set(A ${A}${A}${A}${A})\nset(A ${A}${A}${A}${A})\nset(A ${A}${A}${A}${A})\n"
              "include(CMakeLists.txt)\nadd_subdirectory(.)\nadd_subdirectory(../..)\nadd_library(x a.c)\n");
    CHECK_EQ(targets_of(dir, "x"), std::string{"x!"});
}

TEST_CASE("source scan: a CMake minimum that CMake 4 refuses") {
    const auto minimum = [](std::string_view text) {
        const TempDir dir;
        dir.write("CMakeLists.txt", text);
        const auto found = registry::scan_cmake(dir.path, "x").old_minimum;
        return found ? std::format("{} at {}", found->first, found->second) : std::string{"fine"};
    };
    CHECK_EQ(minimum("# x\ncmake_minimum_required(VERSION 2.8.12)\n"), std::string{"2.8.12 at 2"});
    CHECK_EQ(minimum("cmake_minimum_required(VERSION 3.4 FATAL_ERROR)\n"), std::string{"3.4 at 1"});
    CHECK_EQ(minimum("cmake_minimum_required(VERSION 3.5)\n"), std::string{"fine"});
    CHECK_EQ(minimum("cmake_minimum_required(VERSION 3.10)\n"), std::string{"fine"});
    CHECK_EQ(minimum("cmake_minimum_required(VERSION 2.8...3.28)\n"), std::string{"fine"});
    CHECK_EQ(minimum("project(x)\n"), std::string{"fine"});
    const TempDir empty;
    CHECK(!registry::scan_cmake(empty.path, "x").project);
}

TEST_CASE("source scan: the header programs include") {
    const TempDir dir;
    dir.write("include/reef/reef.h", "");
    dir.write("include/reef/detail.h", "");
    CHECK_EQ(registry::find_header(dir.path, "reef").header.value_or(""), std::string{"reef/reef.h"});
    const TempDir other;
    other.write("include/forest.h", "");
    other.write("include/trees.h", "");
    const auto facts = registry::find_header(other.path, "kelp");
    CHECK(!facts.header);
    CHECK_EQ(facts.candidates.size(), 2UZ);
}

TEST_CASE("licenses: recognized with any holder and layout, and only when the words are the license's") {
    const std::string mit{kMit};
    const auto license = [](const std::string& text) { return registry::recognize_license(text).value_or("unknown"); };
    CHECK_EQ(license("MIT License\n\nCopyright (c) 2019-2024 Jane Doe <jane@example.org>\n\n" + mit),
             std::string{"MIT"});
    CHECK_EQ(license(mit), std::string{"MIT"});
    // The same words as a comment, and with another holder in the disclaimer.
    std::string comment = "/*\n * ";
    for (const char c : mit) {
        comment += c == '\n' ? std::string{"\n * "} : std::string{c};
    }
    CHECK_EQ(license(comment + "*/\n"), std::string{"MIT"});
    auto holder = mit;
    const std::string_view authors = "THE\nAUTHORS OR COPYRIGHT HOLDERS BE";
    REQUIRE(holder.contains(authors));
    holder.replace(holder.find(authors), authors.size(), "JANE DOE BE");
    CHECK_EQ(license(holder), std::string{"MIT"});
    // A sentence more, one less, or other terms: somebody has to read it.
    CHECK_EQ(license(mit + "\nThe Software shall be used for Good, not Evil.\n"), std::string{"unknown"});
    auto shorter = mit;
    shorter.erase(shorter.find("The above copyright"),
                  shorter.find("THE SOFTWARE IS") - shorter.find("The above copyright"));
    CHECK_EQ(license(shorter), std::string{"unknown"});
    auto changed = mit;
    changed.replace(changed.find("without restriction"), 19, "with restriction");
    CHECK_EQ(license(changed), std::string{"unknown"});
    CHECK_EQ(license(""), std::string{"unknown"});
    CHECK_EQ(license("This program is licensed under the MIT license."), std::string{"unknown"});

    const TempDir dir;
    CHECK(!registry::find_license(dir.path));
    dir.write("LICENSE.txt", mit);
    const auto found = registry::find_license(dir.path);
    REQUIRE(found.has_value());
    CHECK_EQ(found->first, std::string{"LICENSE.txt"});
    CHECK_EQ(found->second, std::string{"MIT"});
}
