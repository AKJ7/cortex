/**
 * @file test_cmake_gen.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for parts of the generated CMake: precompiled headers, unity builds and
 *        reproducible builds.
 */
#include "test.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/resources.hpp"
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

TEST_CASE("cmake_gen: reproducible builds per compiler") {
    TempDir dir;
    const auto text = generated(dir, "");
    REQUIRE_OK(text);
    CHECK(text->contains("if(MSVC)\n  add_link_options(LINKER:/INCREMENTAL:NO)"));
    // Every package: path maps (GCC and Clang, MSVC), archives in D mode and content-derived build ids.
    CHECK(text->contains("if(CX_REPRODUCIBLE)\n  set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)"));
    CHECK(text->contains("add_compile_options(\"-ffile-prefix-map=${_cx_map}\")"));
    CHECK(text->contains("add_compile_options(\"/pathmap:${_cx_map}\" \"/pathmap:${_cx_from}${_cx_to}\")"));
    CHECK(text->contains("add_compile_options(/Brepro)"));
    CHECK(text->contains("add_compile_options(/experimental:deterministic)"));
    CHECK(text->contains("\"<FLAGS> -frandom-seed=<OBJECT>\""));
    CHECK(text->contains("set(CMAKE_${_cx_lang}_ARCHIVE_CREATE \"<CMAKE_AR> qcD <TARGET> <LINK_FLAGS> <OBJECTS>\")"));
    CHECK(text->contains("add_link_options(LINKER:--build-id=sha1)"));
    // The root's own targets warn about __DATE__ and __TIME__.
    CHECK(text->contains("  if(CX_REPRODUCIBLE AND NOT MSVC)\n    target_compile_options(\"${target}\" PRIVATE "
                         "$<$<COMPILE_LANGUAGE:C,CXX>:-Wdate-time>)"));
}

TEST_CASE("cmake_gen: test cases are listed when ctest runs") {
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

TEST_CASE("cmake_gen: [[resource]] files are copied next to the programs and installed") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "assets/logo.png", "png"));
    REQUIRE_OK(fs::write_file(dir.path / "fixtures/in.txt", "in"));
    const auto text = generated(dir, "[[resource]]\nfiles = [\"assets/**\"]\nto = \"assets\"\n"
                                     "[[resource]]\nfiles = [\"fixtures/*\"]\ntargets = [\"test:t\"]\n");
    REQUIRE_OK(text);
    const auto logo = (dir.path / "assets" / "logo.png").generic_string();
    const auto fixture = (dir.path / "fixtures" / "in.txt").generic_string();
    // The header, on the library's interface and the programs.
    CHECK(text->contains("file(CONFIGURE OUTPUT \"${CMAKE_BINARY_DIR}/cx_resources/pc/pc/resources.hpp\" CONTENT"));
    CHECK(text->contains("target_include_directories(cx_pc SYSTEM PUBLIC "
                         "\"$<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/cx_resources/pc>\")"));
    CHECK(
        text->contains("target_include_directories(cx_pc_bin SYSTEM PRIVATE \"${CMAKE_BINARY_DIR}/cx_resources/pc\")"));
    // One copy step per directory with programs: the binary's gets the assets, the test's the fixture too.
    CHECK(text->contains(std::format("file(COPY_FILE \"{}\" \"${{dir}}/assets/logo.png\" ONLY_IF_DIFFERENT)", logo)));
    CHECK(text->contains(std::format("file(COPY_FILE \"{}\" \"${{dir}}/in.txt\" ONLY_IF_DIFFERENT)", fixture)));
    CHECK(text->contains("  COMMAND \"${CMAKE_COMMAND}\" \"-Ddir=${CMAKE_BINARY_DIR}\" -P "
                         "\"${CMAKE_BINARY_DIR}/cx_resources/copy-1.cmake\""));
    CHECK(text->contains("  COMMAND \"${CMAKE_COMMAND}\" \"-Ddir=${CX_OUTPUT_DIR}\" -P "
                         "\"${CMAKE_BINARY_DIR}/cx_resources/copy-2.cmake\""));
    CHECK(text->contains(std::format("    \"{}\"\n", logo))); // a changed file copies again
    CHECK(text->contains("if(TARGET cx_pc_bin)\n  add_dependencies(cx_pc_bin cx_resources_2)\nendif()"));
    CHECK(text->contains("if(TARGET cx_test_t)\n  add_dependencies(cx_test_t cx_resources_1)\nendif()"));
    CHECK(text->contains("set_target_properties(cx_test_t PROPERTIES RUNTIME_OUTPUT_DIRECTORY "
                         "\"$<1:${CMAKE_BINARY_DIR}>\")"));
    // Installed for the binaries only: the fixture belongs to the test.
    CHECK(text->contains(
        std::format("install(FILES \"{}\" DESTINATION \"${{CMAKE_INSTALL_DATADIR}}/pc/assets\" COMPONENT bin)", logo)));
    CHECK(!text->contains(std::format("install(FILES \"{}\"", fixture)));

    TempDir plain;
    const auto none = generated(plain, "");
    REQUIRE_OK(none);
    CHECK(!none->contains("cx_resources"));
    // Every program copies the DLLs it links next to itself on Windows.
    CHECK(none->contains("add_custom_command(TARGET cx_pc_bin POST_BUILD COMMAND \"${CMAKE_COMMAND}\" -E "
                         "\"$<IF:$<BOOL:$<TARGET_RUNTIME_DLLS:cx_pc_bin>>,copy_if_different,true>\""));
}

TEST_CASE("cmake_gen: the resources header") {
    const auto cxx = resources::header("my-app", Language::Cxx, true);
    CHECK(cxx.contains("static inline size_t my_app_resource_dir(char* out, size_t size)"));
    CHECK(cxx.contains("inline std::filesystem::path resource_dir()"));
    CHECK(cxx.contains("namespace my_app {"));
    CHECK(cxx.contains("getenv(\"MY_APP_RESOURCE_DIR\")"));
    CHECK(cxx.contains("\"/../share/my-app\""));
    CHECK(cxx.contains("#define MY_APP_RESOURCE_SUBDIR \"\"\n"));
    CHECK(!cxx.contains("@"));
    const auto c = resources::header("icu-data", Language::C, false);
    CHECK(c.contains("#ifndef ICU_DATA_RESOURCES_H\n"));
    CHECK(c.contains("#define ICU_DATA_RESOURCE_SUBDIR \"icu-data\"\n")); // a dependency's directory
    CHECK(!c.contains("std::filesystem"));
    CHECK_EQ(resources::header_name(Language::C), std::string_view{"resources.h"});
}

TEST_CASE("cmake_gen: flags of one language, and the standards of a mixed package") {
    TempDir dir;
    const auto text = generated(dir, "standard = 23\ninterface-standard = 17\nc-standard = 11\n"
                                     "[build]\nc-flags = [\"-Wstrict-prototypes\"]\n"
                                     "cxx-flags = [\"-fno-rtti\", \"-DGT=a>b\"]\n");
    REQUIRE_OK(text);
    CHECK(text->contains("target_compile_options(cx_pc PRIVATE \"$<$<COMPILE_LANGUAGE:C>:-Wstrict-prototypes>\")"));
    CHECK(text->contains("target_compile_options(cx_pc PRIVATE \"$<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>\" "
                         "\"$<$<COMPILE_LANGUAGE:CXX>:-DGT=a$<ANGLE-R>b>\")"));
    // The library compiles as C++23; what uses it needs C++17 only.
    CHECK(text->contains("target_compile_features(cx_pc PRIVATE cxx_std_23 INTERFACE cxx_std_17)"));
    CHECK(text->contains("target_compile_features(cx_pc_bin PRIVATE cxx_std_23)"));
    CHECK(text->contains("set_target_properties(cx_pc PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)"));
    // Without the keys, nothing about them.
    TempDir plain;
    const auto none = generated(plain, "");
    REQUIRE_OK(none);
    CHECK(none->contains("target_compile_features(cx_pc PUBLIC cxx_std_23)"));
    CHECK(!none->contains("C_STANDARD 1"));
}
