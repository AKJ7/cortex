/**
 * @file test_cmake_gen.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for parts of the generated CMake: precompiled headers, unity builds (roadmap 39) and
 *        reproducible builds (roadmap 52).
 */
#include "test.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <string_view>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        // Canonical, like the manifest's root: Windows' temp path may be an 8.3 short name.
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// The generated CMake of a package with a library, a binary and the given cx.toml additions.
Result<std::string> generated(const TempDir& dir, std::string_view extra) {
    for (const auto* file : {"src/lib.cpp", "src/main.cpp", "src/pch.hpp", "tests/t.cpp"}) {
        if (auto written = fs::write_file(dir.path / file, "int f();\n"); !written) {
            return forward_error(written);
        }
    }
    return fs::write_file(dir.path / "cx.toml", std::format("[package]\nname = \"pc\"\n{}", extra))
        .and_then([&] { return load_manifest(dir.path); })
        .and_then([](Manifest m) {
            Resolution res;
            res.root = std::move(m);
            return generate_cmake(res);
        });
}

} // namespace

TEST_CASE("cmake_gen: precompiled headers, shared by the package's programs") {
    TempDir dir;
    const auto text = generated(dir, "[build]\nprecompiled-headers = [\"<vector>\", \"src/pch.hpp\"]\n");
    REQUIRE_OK(text);
    const auto pch = (dir.path / "src" / "pch.hpp").lexically_normal().generic_string();
    CHECK(text->contains(std::format("target_precompile_headers(cx_pc PRIVATE "
                                     "\"$<$<COMPILE_LANGUAGE:CXX>:<vector$<ANGLE-R>>\" "
                                     "\"$<$<COMPILE_LANGUAGE:CXX>:{}>\")",
                                     pch)));
    CHECK(text->contains("target_precompile_headers(cx_pc_bin REUSE_FROM cx_pc)"));
    CHECK(text->contains("target_precompile_headers(cx_test_t REUSE_FROM cx_pc)"));
    CHECK(text->contains("target_compile_options(cx_pc_bin PRIVATE ${CMAKE_CXX_COMPILE_OPTIONS_PIC})"));
    // A shared library's flags differ from its programs': each compiles its own.
    TempDir shared;
    const auto own = generated(shared, "[lib]\nkind = \"shared\"\n[build]\nprecompiled-headers = [\"<vector>\"]\n");
    REQUIRE_OK(own);
    CHECK(!own->contains("REUSE_FROM"));
    CHECK(
        own->contains("target_precompile_headers(cx_pc_bin PRIVATE \"$<$<COMPILE_LANGUAGE:CXX>:<vector$<ANGLE-R>>\")"));
    // None configured: no PCH at all.
    TempDir plain;
    const auto none = generated(plain, "");
    REQUIRE_OK(none);
    CHECK(!none->contains("target_precompile_headers"));
}

TEST_CASE("cmake_gen: unity builds follow the profile's CX_UNITY") {
    TempDir dir;
    const auto text = generated(dir, "");
    REQUIRE_OK(text);
    CHECK(text->contains("  if(CX_UNITY)\n    set_target_properties(\"${target}\" PROPERTIES UNITY_BUILD ON)"));
    CHECK(text->contains("UNITY_BUILD_BATCH_SIZE \"${CX_UNITY_BATCH_SIZE}\""));
}

TEST_CASE("cmake_gen: reproducible builds per compiler (roadmap 52)") {
    TempDir dir;
    const auto text = generated(dir, "");
    REQUIRE_OK(text);
    // Every package: path maps (GCC and Clang, MSVC), archives in D mode and content-derived build ids.
    CHECK(text->contains("if(CX_REPRODUCIBLE)\n  set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)"));
    CHECK(text->contains("add_compile_options(\"-ffile-prefix-map=${_cx_map}\")"));
    CHECK(text->contains("add_compile_options(\"/pathmap:${_cx_map}\")"));
    CHECK(text->contains("add_compile_options(/Brepro)"));
    CHECK(text->contains("\"<FLAGS> -frandom-seed=<OBJECT>\""));
    CHECK(text->contains("set(CMAKE_${_cx_lang}_ARCHIVE_CREATE \"<CMAKE_AR> qcD <TARGET> <LINK_FLAGS> <OBJECTS>\")"));
    CHECK(text->contains("add_link_options(LINKER:--build-id=sha1)"));
    // The root's own targets warn about __DATE__ and __TIME__.
    CHECK(text->contains("  if(CX_REPRODUCIBLE AND NOT MSVC)\n    target_compile_options(\"${target}\" PRIVATE "
                         "-Wdate-time)"));
}

TEST_CASE("cmake_gen: test cases are listed when ctest runs (roadmap 58)") {
    TempDir dir;
    const auto text = generated(dir, "[test]\nframework = \"gtest\"\n");
    REQUIRE_OK(text);
    CHECK(text->contains("function(cx_test_cases target framework program workdir path_prepend)"));
    CHECK(text->contains(std::format("cx_test_cases(cx_test_t gtest \"t\" \"{}\" \"\")", dir.path.generic_string())));
    CHECK(!text->contains("add_test(NAME \"t\""));
    // The discovery script and the cross-compiling fallback.
    CHECK(text->contains("--gtest_list_tests"));
    CHECK(text->contains("if(NOT CMAKE_CROSSCOMPILING_EMULATOR)"));
    CHECK(text->contains("TEST_INCLUDE_FILES"));
    // A shared library's DLL directory goes to the cases' PATH on Windows.
    TempDir shared;
    const auto dll = generated(shared, "[lib]\nkind = \"shared\"\n[test]\nframework = \"cx\"\n");
    REQUIRE_OK(dll);
    CHECK(dll->contains("cx_test_cases(cx_test_t cx \"t\""));
    CHECK(dll->contains("\"$<$<BOOL:${WIN32}>:${CX_OUTPUT_DIR}>\")"));
    // `none` (or nothing): one test per program, and no helpers.
    TempDir plain;
    const auto none = generated(plain, "[test.programs.t]\nframework = \"none\"\n");
    REQUIRE_OK(none);
    CHECK(none->contains("add_test(NAME \"t\" COMMAND cx_test_t"));
    CHECK(!none->contains("cx_test_cases"));
}
