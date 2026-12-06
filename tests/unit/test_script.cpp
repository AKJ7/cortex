/**
 * @file test_script.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for single-file programs (roadmap 40): the embedded manifest and its edits.
 */
#include "test.hpp"

#include "cx/project/manifest_edit.hpp"
#include "cx/project/script.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

using namespace cx;

namespace {

constexpr std::string_view kScript = R"(#!/usr/bin/env -S cx run --script
// /// cx
// [package]
// standard = 20
//
// [dependencies]
// fmt = "^11"   # formatting
// ///

#include <fmt/core.h>
int main() {}
)";

} // namespace

TEST_CASE("script: finding the embedded manifest") {
    const auto block = script::find_block(kScript);
    REQUIRE_OK(block);
    REQUIRE(block->has_value());
    CHECK_EQ((*block)->begin, 1u);
    CHECK_EQ((*block)->end, 7u);
    CHECK_EQ((*block)->toml, "[package]\nstandard = 20\n\n[dependencies]\nfmt = \"^11\"   # formatting\n");

    const auto none = script::find_block("int main() {}\n");
    REQUIRE_OK(none);
    CHECK(!none->has_value());
    const auto unterminated = script::find_block("// /// cx\n// [package]\nint main() {}\n");
    REQUIRE(!unterminated);
    CHECK(unterminated.error().message().contains("doesn't start with `// `"));
    const auto open = script::find_block("// /// cx\n// [package]\n");
    REQUIRE(!open);
    CHECK(open.error().message().contains("has no end"));
    const auto two = script::find_block("// /// cx\n// ///\n// /// cx\n// ///\n");
    REQUIRE(!two);
    CHECK(two.error().message().contains("second embedded manifest"));
}

TEST_CASE("script: editing the manifest keeps the rest of the file") {
    const auto block = script::find_block(kScript);
    REQUIRE_OK(block);
    const auto edited = upsert_dependency((*block)->toml, "dependencies", "zlib", "\"^1.3\"");
    REQUIRE_OK(edited);
    const auto text = script::replace_block(kScript, *block, *edited);
    CHECK(text.starts_with("#!/usr/bin/env -S cx run --script\n// /// cx\n// [package]\n// standard = 20\n//\n"));
    CHECK(text.contains("// fmt = \"^11\"   # formatting\n"));
    CHECK(text.contains("// zlib = \"^1.3\"\n// ///\n\n#include <fmt/core.h>\n"));
    // Reading it back gives the edited manifest.
    const auto again = script::find_block(text);
    REQUIRE_OK(again);
    REQUIRE(again->has_value());
    CHECK_EQ((*again)->toml, *edited);
    // A script without a block gets one, after its shebang line.
    CHECK_EQ(script::replace_block("#!/bin/cx\nint main() {}\n", std::nullopt, "[dependencies]\nfmt = \"^11\"\n"),
             "#!/bin/cx\n// /// cx\n// [dependencies]\n// fmt = \"^11\"\n// ///\nint main() {}\n");
    CHECK_EQ(script::replace_block("int main() {}\n", std::nullopt, ""), "// /// cx\n// ///\nint main() {}\n");
}

TEST_CASE("script: the package a script becomes") {
    const std::filesystem::path file = "/s/hello.cpp";
    const auto m = script::parse(kScript, file, "/cache/scripts/hello");
    REQUIRE_OK(m);
    CHECK_EQ(m->name, "hello");
    CHECK_EQ(m->standard, 20);
    CHECK(m->language == Language::Cxx);
    CHECK_EQ(m->root.generic_string(), "/cache/scripts/hello");
    REQUIRE(m->dependencies.size() == 1u);
    CHECK_EQ(m->dependencies[0].name, "fmt");

    const auto c = script::parse("int main(void) { return 0; }\n", "/s/tool.c", "/b");
    REQUIRE_OK(c);
    CHECK(c->language == Language::C);
    CHECK_EQ(c->standard, 17);
    // A name in the manifest wins over the file's.
    const auto named = script::parse("// /// cx\n// [package]\n// name = \"other\"\n// ///\n", file, "/b");
    REQUIRE_OK(named);
    CHECK_EQ(named->name, "other");
    // Path dependencies are relative to the script's directory.
    const auto local = script::parse("// /// cx\n// [dependencies]\n// lib = { path = \"lib\" }\n// ///\n", file, "/b");
    REQUIRE_OK(local);
    REQUIRE(local->dependencies.size() == 1u);
    CHECK_EQ(local->dependencies[0].path.path.generic_string(), "/s/lib");

    const auto lib = script::parse("// /// cx\n// [lib]\n// kind = \"shared\"\n// ///\n", file, "/b");
    REQUIRE(!lib);
    CHECK(lib.error().message().contains("`[lib]` can't be in a script's manifest"));

    CHECK_EQ(script::package_name("/s/my tool.cpp"), "my-tool");
    CHECK_EQ(script::package_name("/s/2fast.cpp"), "s-2fast");
}

TEST_CASE("script: the compiled copy keeps the script's line numbers") {
    CHECK_EQ(script::compiled_source("#!/usr/bin/env cx\nint main() {}\n", "/s/a b.cpp"),
             "#line 1 \"/s/a b.cpp\"\n\nint main() {}\n");
    CHECK_EQ(script::compiled_source("int main() {}\n", "/s/x.cpp"), "#line 1 \"/s/x.cpp\"\nint main() {}\n");
}
