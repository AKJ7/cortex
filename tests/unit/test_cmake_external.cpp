/**
 * @file test_cmake_external.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for reading plain CMake dependencies' usage requirements from CMake's file API.
 */
#include "test.hpp"

#include "cx/buildsys/cmake_external.hpp"
#include "cx/formats/json.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace cx;

TEST_CASE("cmake_external: fragments split as a shell would") {
    CHECK_EQ(cmake_external::split_fragment("-g  -O2"), (std::vector<std::string>{"-g", "-O2"}));
    CHECK_EQ(cmake_external::split_fragment("-DNAME=\"a b\" 'x y' c\\ d"),
             (std::vector<std::string>{"-DNAME=a b", "x y", "c d"}));
    CHECK(cmake_external::split_fragment("").empty());
    CHECK_EQ(cmake_external::link_items({"-framework", "A", "-lm", "-Xlinker", "-x", "lib.a"}),
             (std::vector<std::vector<std::string>>{{"-framework", "A"}, {"-lm"}, {"-Xlinker", "-x"}, {"lib.a"}}));
    // Two weak frameworks: each keeps its own option.
    CHECK_EQ(cmake_external::link_items({"-Xlinker", "-weak_framework", "-Xlinker", "A", "-Xlinker", "-weak_framework",
                                         "-Xlinker", "B", "-Xlinker", "-x", "-Xlinker", "-y"}),
             (std::vector<std::vector<std::string>>{{"-Xlinker", "-weak_framework", "-Xlinker", "A"},
                                                    {"-Xlinker", "-weak_framework", "-Xlinker", "B"},
                                                    {"-Xlinker", "-x"},
                                                    {"-Xlinker", "-y"}}));
    CHECK_EQ(cmake_external::probe_target("my-lib"), std::string{"cx_probe_my_lib"});
}

TEST_CASE("cmake_external: Windows fragments keep their backslashes") {
    using cmake_external::Shell;
    // CMake on Windows writes the file API's fragments for Windows' command line, as `CommandLineToArgvW` reads it.
    CHECK_EQ(cmake_external::split_fragment(R"(_deps\curl-build\lib\libcurl.lib ws2_32.lib)", Shell::Windows),
             (std::vector<std::string>{R"(_deps\curl-build\lib\libcurl.lib)", "ws2_32.lib"}));
    CHECK_EQ(cmake_external::split_fragment(R"("C:\Program Files\x.lib"  /DNAME=\"v\" 'a b')", Shell::Windows),
             (std::vector<std::string>{R"(C:\Program Files\x.lib)", R"(/DNAME="v")", "'a", "b'"}));
    // Backslashes before a quote: each pair is one, an odd one escapes the quote.
    CHECK_EQ(cmake_external::split_fragment(R"("C:\dir\\" a\\\"b)", Shell::Windows),
             (std::vector<std::string>{R"(C:\dir\)", R"(a\"b)"}));
    CHECK(cmake_external::split_fragment("", Shell::Windows).empty());

    const auto base = json::parse(R"({"link": {"commandFragments": []}})");
    // A bare name is a library the linker searches for (`bcrypt.lib`), unless the build tree makes it.
    const auto probe = json::parse(R"({"link": {"commandFragments": [
        {"fragment": "_deps\\curl-build\\lib\\libcurl.lib", "role": "libraries"},
        {"fragment": "bcrypt.lib", "role": "libraries"}, {"fragment": "top.lib", "role": "libraries"}]}})");
    REQUIRE_OK(base);
    REQUIRE_OK(probe);
    const auto used = cmake_external::difference(*probe, *base, "/build", Shell::Windows, {"top.lib"});
    CHECK_EQ(used.libraries,
             (std::vector<std::filesystem::path>{
                 (std::filesystem::path{"/build"} / R"(_deps\curl-build\lib\libcurl.lib)").lexically_normal(),
                 std::filesystem::path{"/build/top.lib"}}));
    CHECK_EQ(used.link_items, (std::vector<std::string>{"bcrypt.lib"}));
    // POSIX link lines name searched libraries `-lname`, so a bare word stays a file there.
    CHECK_EQ(cmake_external::difference(*probe, *base, "/build", Shell::Posix).link_items, std::vector<std::string>{});
}

TEST_CASE("cmake_external: every spelling of a standard flag is a standard flag") {
    CHECK(cmake_external::is_standard_flag("-std=c++17"));
    CHECK(cmake_external::is_standard_flag("-std=gnu++17"));
    CHECK(cmake_external::is_standard_flag("-std:c++17"));
    CHECK(cmake_external::is_standard_flag("/std:c++17"));
    CHECK(!cmake_external::is_standard_flag("-stdlib=libc++"));
    CHECK(!cmake_external::is_standard_flag("/stdlib"));
    CHECK(!cmake_external::is_standard_flag("-fopenmp"));

    // MSVC: a dependency's `cxx_std_17` never lands after its user's `-std:c++20`.
    const auto base = json::parse(R"({"compileGroups": [{"compileCommandFragments": [{"fragment": "/nologo"}]}]})");
    const auto probe = json::parse(R"({"compileGroups": [{"compileCommandFragments": [
        {"fragment": "/nologo"}, {"fragment": "-std:c++17 /std:c++17 /EHsc"}]}]})");
    REQUIRE_OK(base);
    REQUIRE_OK(probe);
    const auto used = cmake_external::difference(*probe, *base, "/build", cmake_external::Shell::Windows);
    CHECK_EQ(used.flags, (std::vector<std::string>{"/EHsc"}));
}

TEST_CASE("cmake_external: a probe's usage is what it gets beyond the base probe") {
    const auto base = json::parse(R"({
      "compileGroups": [{"compileCommandFragments": [{"fragment": "-g"}, {"fragment": "-fno-diagnostics-color"}],
                         "defines": [{"define": "BASE=1"}]}],
      "link": {"commandFragments": [{"fragment": "-g", "role": "flags"}]}
    })");
    const auto probe = json::parse(R"({
      "compileGroups": [{"compileCommandFragments": [{"fragment": "-g"}, {"fragment": "-fno-diagnostics-color"},
                                                     {"fragment": "-std=gnu++17 -fopenmp"}],
                         "includes": [{"path": "/src/greet/include", "isSystem": true}, {"path": "/gen"}],
                         "defines": [{"define": "BASE=1"}, {"define": "GREET_SHARED=0"}]}],
      "link": {"commandFragments": [{"fragment": "-g", "role": "flags"}, {"fragment": "-Wl,--as-needed", "role": "flags"},
                                    {"fragment": "_deps/greet/libgreet.a", "role": "libraries"},
                                    {"fragment": "-lm", "role": "libraries"},
                                    {"fragment": "/usr/lib/libz.a", "role": "libraries"}]}
    })");
    REQUIRE_OK(base);
    REQUIRE_OK(probe);
    const auto used = cmake_external::difference(*probe, *base, "/build");
    REQUIRE(used.includes.size() == 2);
    CHECK_EQ(used.includes[0].dir, std::filesystem::path{"/src/greet/include"});
    CHECK(used.includes[0].system);
    CHECK(!used.includes[1].system);
    CHECK_EQ(used.defines, (std::vector<std::string>{"GREET_SHARED=0"}));
    // The dependency's standard doesn't count: its users' standard wins, as with CMake.
    CHECK_EQ(used.flags, (std::vector<std::string>{"-fopenmp"}));
    CHECK_EQ(used.libraries, (std::vector<std::filesystem::path>{"/build/_deps/greet/libgreet.a", "/usr/lib/libz.a"}));
    CHECK_EQ(used.link_items, (std::vector<std::string>{"-lm", "-Wl,--as-needed"}));

    // Apple frameworks: the name after -framework is no library file, and the base's cancel whole.
    const auto apple_base = json::parse(R"({"link": {"commandFragments": [
        {"fragment": "-framework Foundation", "role": "libraries"}]}})");
    const auto apple = json::parse(R"({"link": {"commandFragments": [
        {"fragment": "_deps/curl/libcurl.a", "role": "libraries"},
        {"fragment": "-framework SystemConfiguration", "role": "libraries"},
        {"fragment": "-framework", "role": "libraries"}, {"fragment": "CoreFoundation", "role": "libraries"},
        {"fragment": "-framework Foundation", "role": "libraries"}]}})");
    REQUIRE_OK(apple_base);
    REQUIRE_OK(apple);
    const auto frameworks = cmake_external::difference(*apple, *apple_base, "/build");
    CHECK_EQ(frameworks.libraries, (std::vector<std::filesystem::path>{"/build/_deps/curl/libcurl.a"}));
    CHECK_EQ(frameworks.link_items,
             (std::vector<std::string>{"-framework", "SystemConfiguration", "-framework", "CoreFoundation"}));
}

TEST_CASE("cmake_external: what CMake made of a toolchain") {
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec) / "cx-test-cmake-toolchain";
    (void)fs::remove_all(dir);
    const auto reply = dir / ".cmake" / "api" / "v1" / "reply";
    const auto write = [&](const std::string& name, const std::string& text) {
        return fs::write_file(reply / name, text);
    };
    REQUIRE_OK(write("index-2026.json", R"({"reply": {"codemodel-v2": {"jsonFile": "codemodel.json"},
                                                      "toolchains-v1": {"jsonFile": "toolchains.json"}}})"));
    REQUIRE_OK(write("codemodel.json", R"({"configurations": [{"targets": [
        {"name": "cx_probe", "jsonFile": "probe.json"}, {"name": "cx_probe__c", "jsonFile": "probe_c.json"},
        {"name": "cx_probe__shared", "jsonFile": "shared.json"}]}]})"));
    REQUIRE_OK(write("toolchains.json", R"({"toolchains": [
        {"language": "CXX", "compiler": {"path": "/sdk/bin/em++", "id": "Clang"}},
        {"language": "C", "compiler": {"path": "/sdk/bin/emcc", "id": "Clang"}}]})"));
    REQUIRE_OK(write("probe.json", R"({"nameOnDisk": "cx_probe.js",
        "compileGroups": [{"language": "CXX", "compileCommandFragments": [{"fragment": "-sUSE_PTHREADS=0 -g"},
                                                                          {"fragment": "-std=gnu++17"}],
                           "defines": [{"define": "FROM_TOOLCHAIN"}]}],
        "link": {"commandFragments": [{"fragment": "-g -sEXPORT_ALL=1", "role": "flags"}]}})"));
    REQUIRE_OK(write("probe_c.json", R"({"compileGroups": [{"language": "C",
        "compileCommandFragments": [{"fragment": "-g -std=gnu11"}]}]})"));
    REQUIRE_OK(write("shared.json", R"({"type": "STATIC_LIBRARY"})"));
    const auto t = cmake_external::read_toolchain(dir);
    REQUIRE_OK(t);
    CHECK_EQ(t->compilers.find(Language::Cxx)->second, std::filesystem::path{"/sdk/bin/em++"});
    CHECK_EQ(t->compilers.find(Language::C)->second, std::filesystem::path{"/sdk/bin/emcc"});
    // The probe's standard isn't the targets': each target has its own.
    CHECK_EQ(t->compile_flags.find(Language::Cxx)->second, (std::vector<std::string>{"-sUSE_PTHREADS=0", "-g"}));
    CHECK_EQ(t->compile_flags.find(Language::C)->second, (std::vector<std::string>{"-g"}));
    CHECK_EQ(t->defines, (std::vector<std::string>{"FROM_TOOLCHAIN"}));
    CHECK_EQ(t->executable_link_flags, (std::vector<std::string>{"-g", "-sEXPORT_ALL=1"}));
    // A platform without shared libraries makes the shared probe static.
    CHECK(!t->shared_libraries);
    CHECK_EQ(t->executable_suffix, std::string{".js"});
    (void)fs::remove_all(dir);
}

TEST_CASE("cmake_external: link.exe gets none of the compiler's flags") {
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec) / "cx-test-cmake-msvc-link";
    (void)fs::remove_all(dir);
    const auto reply = dir / ".cmake" / "api" / "v1" / "reply";
    const auto write = [&](const std::string& name, const std::string& text) {
        return fs::write_file(reply / name, text);
    };
    REQUIRE_OK(write("index-2026.json", R"({"reply": {"codemodel-v2": {"jsonFile": "codemodel.json"},
                                                      "toolchains-v1": {"jsonFile": "toolchains.json"}}})"));
    REQUIRE_OK(write("codemodel.json", R"({"configurations": [{"targets": [
        {"name": "cx_probe", "jsonFile": "probe.json"}, {"name": "cx_probe__shared", "jsonFile": "shared.json"}]}]})"));
    REQUIRE_OK(write("toolchains.json", R"({"toolchains": [
        {"language": "CXX", "compiler": {"path": "C:/VC/cl.exe", "id": "MSVC"}}]})"));
    REQUIRE_OK(write("probe.json", R"({"nameOnDisk": "cx_probe.exe",
        "compileGroups": [{"language": "CXX", "compileCommandFragments": [{"fragment": "/DWIN32 /O2 -std:c++20 -MT"}]}],
        "link": {"commandFragments": [{"fragment": "/DWIN32 /O2 -MT", "role": "flags"},
                                      {"fragment": "/machine:x64 /INCREMENTAL:NO", "role": "flags"},
                                      {"fragment": "kernel32.lib", "role": "libraries"}]}})"));
    REQUIRE_OK(write("shared.json", R"({"type": "SHARED_LIBRARY",
        "compileGroups": [{"language": "CXX", "compileCommandFragments": [{"fragment": "/DWIN32 /O2 -MT"}]}],
        "link": {"commandFragments": [{"fragment": "/machine:x64", "role": "flags"}]}})"));
    const auto t = cmake_external::read_toolchain(dir);
    REQUIRE_OK(t);
    CHECK_EQ(t->compile_flags.find(Language::Cxx)->second, (std::vector<std::string>{"/DWIN32", "/O2", "-MT"}));
    CHECK_EQ(t->executable_link_flags, (std::vector<std::string>{"/machine:x64", "/INCREMENTAL:NO"}));
    CHECK_EQ(t->shared_link_flags, (std::vector<std::string>{"/machine:x64"}));
    (void)fs::remove_all(dir);
}

TEST_CASE("cmake_external: only probes of what CMake builds need a build step") {
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec) / "cx-test-cmake-build-step";
    (void)fs::remove_all(dir);
    const auto reply = dir / ".cmake" / "api" / "v1" / "reply";
    const auto write = [&](const std::filesystem::path& file, const std::string& text) {
        return fs::write_file(file, text);
    };
    REQUIRE_OK(write(reply / "index-2026.json", R"({"reply": {"codemodel-v2": {"jsonFile": "codemodel.json"}}})"));
    REQUIRE_OK(write(reply / "codemodel.json", R"({"configurations": [{"targets": [
        {"name": "cx_probe", "jsonFile": "probe.json"}, {"name": "cx_probe_zlib", "jsonFile": "zlib.json"},
        {"name": "cx_probe_greet", "jsonFile": "greet.json"}, {"name": "cx_probe_words", "jsonFile": "words.json"}]}]})"));
    REQUIRE_OK(write(reply / "probe.json", R"({"type": "EXECUTABLE"})"));
    // zlib is found (an imported target): nothing to build. greet is a library of the build.
    REQUIRE_OK(write(reply / "zlib.json", R"({"type": "EXECUTABLE"})"));
    REQUIRE_OK(write(reply / "greet.json", R"({"type": "EXECUTABLE", "dependencies": [{"id": "greet::@1"}]})"));
    REQUIRE_OK(write(reply / "words.json", R"({"type": "EXECUTABLE"})"));
    std::map<std::string, cmake_external::Usage> usages;
    usages["zlib"].libraries = {"/usr/lib/libz.so"};
    usages["greet"].libraries = {dir / "_deps" / "greet" / "libgreet.a"};
    // A library file below the build tree is built there, even without a target CMake knows about.
    usages["words"].libraries = {dir / "words" / "libwords.a"};
    auto step = cmake_external::build_step(dir, usages);
    REQUIRE_OK(step);
    CHECK_EQ(step->targets, (std::vector<std::string>{"cx_probe_greet", "cx_probe_words"}));
    // No cache: `cmake --build`.
    CHECK(!step->ninja.has_value());
    // CMake's Ninja files are built with its Ninja, directly; other generators keep `cmake --build`.
    const auto ninja = dir / "bin" / "ninja";
    REQUIRE_OK(write(ninja, ""));
    REQUIRE_OK(write(dir / "CMakeCache.txt", std::format("# comment\nCMAKE_GENERATOR:INTERNAL=Ninja\r\n"
                                                         "CMAKE_MAKE_PROGRAM:FILEPATH={}\n",
                                                         ninja.string())));
    step = cmake_external::build_step(dir, usages);
    REQUIRE_OK(step);
    CHECK_EQ(step->ninja, std::optional<std::filesystem::path>{ninja});
    REQUIRE_OK(write(dir / "CMakeCache.txt", std::format("CMAKE_GENERATOR:INTERNAL=Ninja Multi-Config\n"
                                                         "CMAKE_MAKE_PROGRAM:FILEPATH={}\n",
                                                         ninja.string())));
    step = cmake_external::build_step(dir, usages);
    REQUIRE_OK(step);
    CHECK(!step->ninja.has_value());
    // Only found packages: nothing to build.
    usages.erase("greet");
    usages.erase("words");
    step = cmake_external::build_step(dir, usages);
    REQUIRE_OK(step);
    CHECK(step->targets.empty());
    // A dependency without a probe is an error, as in read().
    usages["missing"] = {};
    CHECK_ERR(cmake_external::build_step(dir, usages));
    (void)fs::remove_all(dir);
}
