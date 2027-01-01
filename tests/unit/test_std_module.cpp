/**
 * @file test_std_module.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `import std`: compilers' macros, the module JSON files, identities and commands.
 */
#include "test.hpp"

#include "cx/buildsys/std_module.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

using namespace cx;
using std_module::Compiler;
using std_module::Kind;
using std_module::Library;

namespace {

Compiler gcc15() {
    return Compiler{.program = "/usr/bin/g++",
                    .kind = Kind::Gcc,
                    .version = "15.2.0",
                    .library = Library::Libstdcxx,
                    .library_release = 15};
}

Compiler clang21() {
    return Compiler{.program = "/usr/bin/clang++",
                    .kind = Kind::Clang,
                    .version = "21.1.8",
                    .library = Library::Libstdcxx,
                    .library_release = 15};
}

bool contains(const std::vector<std::string>& argv, std::string_view arg) { return std::ranges::contains(argv, arg); }

} // namespace

TEST_CASE("std module: compilers from their predefined macros") {
    const auto gcc = std_module::parse_predefines("#define __GNUC__ 15\n#define __GNUC_MINOR__ 2\n"
                                                  "#define __GNUC_PATCHLEVEL__ 0\n#define __GLIBCXX__ 20250808\n"
                                                  "#define _GLIBCXX_RELEASE 15\n");
    CHECK(gcc.kind == Kind::Gcc);
    CHECK_EQ(gcc.version, std::string{"15.2.0"});
    CHECK(gcc.library == Library::Libstdcxx);
    CHECK_EQ(gcc.library_release, 15);
    CHECK_EQ(gcc.describe(), std::string{"GCC 15.2.0 with libstdc++ 15"});

    // Clang defines __GNUC__ too; __clang__ wins.
    const auto clang = std_module::parse_predefines("#define __GNUC__ 4\n#define __clang__ 1\n"
                                                    "#define __clang_major__ 21\n#define __clang_minor__ 1\n"
                                                    "#define __clang_patchlevel__ 8\n#define _LIBCPP_VERSION 210108\n");
    CHECK(clang.kind == Kind::Clang);
    CHECK_EQ(clang.version, std::string{"21.1.8"});
    CHECK(clang.library == Library::Libcxx);

    const auto apple = std_module::parse_predefines("#define __clang__ 1\n#define __apple_build_version__ 16000026\n"
                                                    "#define __clang_major__ 16\n");
    CHECK(apple.kind == Kind::AppleClang);

    const auto msvc = std_module::parse_predefines("#define _MSC_FULL_VER 194435207\n");
    CHECK(msvc.kind == Kind::Msvc);
    CHECK_EQ(msvc.version, std::string{"19.44.35207"});
    CHECK(msvc.library == Library::MsvcStl);

    // cl and clang-cl answer through a preprocessed file; cl leaves Clang's macros alone.
    const auto cl = std_module::parse_predefines(std_module::msvc_macros(
        "\r\n\r\ncx_msc_full_ver = \"194435207\"\r\ncx_clang_major = \"__clang_major__\"\r\n"
        "cx_clang_minor = \"__clang_minor__\"\r\ncx_clang_patch = \"__clang_patchlevel__\"\r\n"));
    CHECK(cl.kind == Kind::Msvc);
    CHECK_EQ(cl.version, std::string{"19.44.35207"});
    const auto clang_cl = std_module::parse_predefines(
        std_module::msvc_macros("cx_msc_full_ver = \"194435207\"\ncx_clang_major = \"22\"\n"
                                "cx_clang_minor = \"1\"\ncx_clang_patch = \"8\"\n"));
    CHECK(clang_cl.kind == Kind::Clang);
    CHECK_EQ(clang_cl.version, std::string{"22.1.8"});
    CHECK(clang_cl.library == Library::MsvcStl);
    CHECK_ERR(std_module::check_supported(clang_cl));
}

TEST_CASE("std module: which compilers can import std") {
    CHECK_OK(std_module::check_supported(gcc15()));
    CHECK_OK(std_module::check_supported(clang21()));
    auto old_gcc = gcc15();
    old_gcc.version = "14.2.0";
    old_gcc.library_release = 14;
    CHECK_ERR(std_module::check_supported(old_gcc));
    // Clang with an older libstdc++ has no module sources to build.
    auto clang_old_lib = clang21();
    clang_old_lib.library_release = 13;
    const auto refused = std_module::check_supported(clang_old_lib);
    REQUIRE(!refused);
    CHECK(refused.error().message().find("clang@22") != std::string::npos);
    CHECK(refused.error().message().find("Clang 21.1.8 with libstdc++ 13") != std::string::npos);
    auto clang18_libcxx = clang21();
    clang18_libcxx.version = "18.1.0";
    clang18_libcxx.library = Library::Libcxx;
    CHECK_OK(std_module::check_supported(clang18_libcxx));
    clang18_libcxx.library = Library::Libstdcxx;
    CHECK_ERR(std_module::check_supported(clang18_libcxx)); // libstdc++ needs Clang 19
    CHECK_OK(std_module::check_supported(Compiler{.kind = Kind::Msvc, .version = "19.35.32215"}));
    CHECK_ERR(std_module::check_supported(Compiler{.kind = Kind::Msvc, .version = "19.34.0"}));
    CHECK_ERR(std_module::check_supported(Compiler{.kind = Kind::AppleClang, .version = "16.0.0"}));
}

TEST_CASE("std module: libstdc++.modules.json") {
    const auto modules = std_module::parse_modules_json(R"({
  "version": 1,
  "revision": 1,
  "modules": [
    {"logical-name": "std.compat", "source-path": "/usr/include/c++/15/bits/std.compat.cc", "is-std-library": true},
    {"logical-name": "std", "source-path": "/usr/include/c++/15/bits/std.cc", "is-std-library": true}
  ]
})",
                                                        "/usr/lib/gcc/x86_64-linux-gnu/15/libstdc++.modules.json");
    REQUIRE_OK(modules);
    REQUIRE(modules->size() == 2u);
    CHECK_EQ((*modules)[0].name, std::string{"std"}); // std first: std.compat imports it
    CHECK_EQ((*modules)[0].source.generic_string(), std::string{"/usr/include/c++/15/bits/std.cc"});
    CHECK_EQ((*modules)[1].name, std::string{"std.compat"});
    CHECK((*modules)[0].include_dirs.empty());
}

TEST_CASE("std module: libc++.modules.json with relative paths and include directories") {
    const auto modules = std_module::parse_modules_json(R"({
  "version": 1, "revision": 1,
  "modules": [
    {"logical-name": "std", "source-path": "../../share/libc++/v1/std.cppm", "is-std-library": true,
     "local-arguments": {"system-include-directories": ["../../share/libc++/v1"]}}
  ]
})",
                                                        "/opt/llvm/lib/x86_64-unknown-linux-gnu/libc++.modules.json");
    REQUIRE_OK(modules);
    REQUIRE(modules->size() == 1u);
    CHECK_EQ((*modules)[0].source.generic_string(), std::string{"/opt/llvm/share/libc++/v1/std.cppm"});
    REQUIRE((*modules)[0].include_dirs.size() == 1u);
    CHECK_EQ((*modules)[0].include_dirs[0].generic_string(), std::string{"/opt/llvm/share/libc++/v1"});

    CHECK_ERR(std_module::parse_modules_json(R"({"modules": [{"logical-name": "std.compat", "source-path": "x"}]})",
                                             "/x/libc++.modules.json"));
    CHECK_ERR(std_module::parse_modules_json("not json", "/x/libc++.modules.json"));
}

TEST_CASE("std module: the flags that change a BMI") {
    const std::vector<std::string> flags{
        "-O2", "-g",    "-Wall",   "-fsanitize=address", "-DNDEBUG",       "-D_GLIBCXX_ASSERTIONS", "-MD",
        "-MF", "dep.d", "-target", "aarch64-linux-gnu",  "-march=armv8-a", "-fno-exceptions",       "-stdlib=libc++"};
    const auto kept = std_module::identity_flags(flags);
    CHECK_EQ(kept,
             (std::vector<std::string>{"-fsanitize=address", "-D_GLIBCXX_ASSERTIONS", "-target", "aarch64-linux-gnu",
                                       "-march=armv8-a", "-fno-exceptions", "-stdlib=libc++"}));
    CHECK_EQ(std_module::identity_flags({"/O2", "/MD", "/W4"}), (std::vector<std::string>{"/MD"}));
}

TEST_CASE("std module: the identity changes with what matters, and only that") {
    const std::vector<std_module::Module> modules{{.name = "std", .source = "/nonexistent/std.cc"}};
    const std_module::Request base{.compiler = gcc15(), .standard = 23, .flags = {"-O0", "-g"}};
    const auto id = std_module::identity(base, modules);
    CHECK_EQ(id.size(), std::size_t{16});
    CHECK_EQ(id, std_module::identity(base, modules)); // stable

    auto other_opt = base;
    other_opt.flags = {"-O3", "-DNDEBUG", "-Wall", "-Wextra"};
    CHECK_EQ(std_module::identity(other_opt, modules), id);

    for (const auto& flag : {"-fsanitize=address", "-D_GLIBCXX_ASSERTIONS", "-fno-exceptions", "-fno-rtti",
                             "-fPIC-ignored-but-m", "-m32"}) {
        auto changed = base;
        changed.flags.emplace_back(flag);
        const bool matters = std::string_view{flag} != "-fPIC-ignored-but-m";
        CHECK_EQ(std_module::identity(changed, modules) != id, matters);
    }
    auto newer = base;
    newer.standard = 26;
    CHECK(std_module::identity(newer, modules) != id);
    auto clang = base;
    clang.compiler = clang21();
    CHECK(std_module::identity(clang, modules) != id);
    auto version = base;
    version.compiler.version = "15.2.1";
    CHECK(std_module::identity(version, modules) != id);
}

TEST_CASE("std module: compile commands") {
    const std_module::Module std_mod{.name = "std", .source = "/usr/include/c++/15/bits/std.cc"};
    const std_module::Module compat{.name = "std.compat", .source = "/usr/include/c++/15/bits/std.compat.cc"};
    const std_module::Request gcc{.compiler = gcc15(), .standard = 23, .flags = {"-O2", "-fsanitize=address"}};
    const auto g = std_module::compile_command(gcc, std_mod, "/c/std.gcm", "/c/std.o", {});
    CHECK_EQ(g.front(), std::string{"/usr/bin/g++"});
    CHECK(contains(g, "-std=c++23"));
    CHECK(contains(g, "-fmodules-ts"));
    CHECK(contains(g, "-fmodule-mapper=/c/std.o.map"));
    CHECK(contains(g, "-fPIC"));
    CHECK(contains(g, "-fsanitize=address"));
    CHECK(!contains(g, "-O2"));
    CHECK_EQ(std_module::gcc_mapper({{"std", "/c/std.gcm"}, {"std.compat", "/c/x.gcm"}}),
             std::string{"std /c/std.gcm\nstd.compat /c/x.gcm\n"});

    const std_module::Request clang{.compiler = clang21(), .standard = 26, .flags = {}};
    const auto c =
        std_module::compile_command(clang, compat, "/c/std.compat.pcm", "/c/std.compat.o", {{"std", "/c/std.pcm"}});
    CHECK(contains(c, "-std=c++26"));
    CHECK(contains(c, "-x"));
    CHECK(contains(c, "c++-module"));
    CHECK(contains(c, "-fmodule-output=/c/std.compat.pcm"));
    CHECK(contains(c, "-fmodule-file=std=/c/std.pcm"));
}

TEST_CASE("std module: how CMake gets it") {
    CHECK(std_module::cmake_uses_cache(clang21(), false));
    CHECK(!std_module::cmake_uses_cache(clang21(), true)); // a toolchain file's flags are CMake's
#ifndef _WIN32
    // GCC reads them through `cx __gcc-mapper`, whose command line can't quote a path.
    CHECK(std_module::cmake_uses_cache(gcc15(), false, {"/usr/bin/cx", "/home/me/my-app_1.0"}));
    CHECK(!std_module::cmake_uses_cache(gcc15(), false, {"/usr/bin/cx", "/home/me/my app"}));
    CHECK(!std_module::cmake_uses_cache(gcc15(), false, {"/usr/bin/cx", "/home/me/a$b"}));
    CHECK(!std_module::cmake_uses_cache(gcc15(), true, {"/usr/bin/cx"}));
#endif
    CHECK(!std_module::cmake_uses_cache(gcc15(), false)); // the paths aren't known

    const std::vector<std_module::Module> modules{
        {.name = "std", .source = "/usr/include/c++/15/bits/std.cc"},
        {.name = "std.compat", .source = "/usr/include/c++/15/bits/std.compat.cc"}};
    const std_module::Request gcc{.compiler = gcc15(), .standard = 23, .flags = {}};
    const auto sources = std_module::cmake_args(gcc, modules, std::nullopt);
    CHECK(contains(sources, "-DCX_STD_MODULE=sources"));
    CHECK(contains(sources, "-DCX_STD_STANDARD=23"));
    CHECK(contains(sources, "-DCX_STD_SOURCES=/usr/include/c++/15/bits/std.cc;/usr/include/c++/15/bits/std.compat.cc"));
    CHECK(contains(sources, "-DCX_STD_BASE_DIRS=/usr/include/c++/15/bits"));

    std_module::Built built{.identity = "x", .dir = "/c", .bmis = {{"std", "/c/std.pcm"}}, .objects = {"/c/std.o"}};
    const auto mapped = std_module::cmake_args(gcc, modules, built, "/usr/bin/cx");
    CHECK(contains(mapped, "-DCX_STD_MODULE=mapper"));
    CHECK(contains(mapped, "-DCX_STD_MAPPER=/usr/bin/cx"));
    CHECK(contains(mapped, "-DCX_STD_BMIS=std=/c/std.pcm"));
    CHECK(contains(mapped, "-DCX_STD_BASE_DIRS=/usr/include/c++/15/bits")); // for a CMake that can't use the mapper
    const std_module::Request clang{.compiler = clang21(), .standard = 23, .flags = {}};
    const auto cached = std_module::cmake_args(clang, modules, built);
    CHECK(contains(cached, "-DCX_STD_MODULE=cached"));
    CHECK(contains(cached, "-DCX_STD_BMIS=std=/c/std.pcm"));
    CHECK(contains(cached, "-DCX_STD_OBJECTS=/c/std.o"));
}

TEST_CASE("std module: GCC's module mapper answers from CMake's map and the cached modules") {
    auto modules = std_module::parse_gcc_mapper("$root .\n# a comment\nshapes CMakeFiles/cx_a.dir/shapes.gcm\r\n"
                                                "shapes:detail CMakeFiles/cx_a.dir/shapes-detail.gcm\n\nbroken\n");
    CHECK_EQ(modules.size(), 2u);
    modules.emplace("std", "/cache/std modules/std.gcm");
    // What GCC 15 sends, message by message.
    CHECK_EQ(std_module::gcc_mapper_answer("HELLO 1 GCC ''", modules), "HELLO 1 cx\n");
    CHECK_EQ(std_module::gcc_mapper_answer("HELLO 1 GCC 'main.cpp' ;\nMODULE-REPO", modules),
             "HELLO 1 cx ;\nPATHNAME .\n");
    CHECK_EQ(std_module::gcc_mapper_answer("INCLUDE-TRANSLATE /usr/include/stdc-predef.h", modules), "BOOL FALSE\n");
    CHECK_EQ(std_module::gcc_mapper_answer("MODULE-EXPORT shapes", modules),
             "PATHNAME CMakeFiles/cx_a.dir/shapes.gcm\n");
    CHECK_EQ(std_module::gcc_mapper_answer("MODULE-COMPILED shapes", modules), "OK\n");
    CHECK_EQ(std_module::gcc_mapper_answer("MODULE-IMPORT 'shapes:detail' ;\nMODULE-IMPORT std", modules),
             "PATHNAME CMakeFiles/cx_a.dir/shapes-detail.gcm ;\nPATHNAME '/cache/std modules/std.gcm'\n");
    CHECK_EQ(std_module::gcc_mapper_answer("MODULE-IMPORT 'sh\\61pes'", modules),
             "PATHNAME CMakeFiles/cx_a.dir/shapes.gcm\n");
    CHECK(std_module::gcc_mapper_answer("MODULE-IMPORT nope", modules).starts_with("ERROR "));
    CHECK(std_module::gcc_mapper_answer("MODULE-IMPORT", modules).starts_with("ERROR "));
    CHECK(std_module::gcc_mapper_answer("", modules).starts_with("ERROR "));
}
