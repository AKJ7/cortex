/**
 * @file test_check.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx check`: compile commands, syntax-only arguments and depfiles.
 */
#include "test.hpp"

#include "cx/buildsys/check.hpp"

#include <string>
#include <vector>

using namespace cx;

TEST_CASE("check: reading compile_commands.json") {
    const auto commands = check::parse_compile_commands(R"([
  {
    "directory": "/b",
    "command": "/usr/bin/c++ -DX=\"a b\" -I/inc -o CMakeFiles/x.dir/a.cpp.o -c /src/a.cpp",
    "file": "/src/a.cpp",
    "output": "CMakeFiles/x.dir/a.cpp.o"
  },
  {"directory": "/b", "arguments": ["cc", "-c", "rel.c"], "file": "rel.c", "extra": {"x": [1, true, null]}}
])");
    REQUIRE_OK(commands);
    REQUIRE(commands->size() == 2u);
    CHECK_EQ((*commands)[0].file.generic_string(), "/src/a.cpp");
#ifndef _WIN32
    REQUIRE((*commands)[0].arguments.size() == 7u);
    CHECK_EQ((*commands)[0].arguments[1], "-DX=a b"); // the shell quotes are removed
#endif
    CHECK_EQ((*commands)[1].arguments, (std::vector<std::string>{"cc", "-c", "rel.c"}));
    CHECK_EQ((*commands)[1].file.generic_string(), "/b/rel.c");
    CHECK_ERR(check::parse_compile_commands("{}"));
    CHECK_ERR(check::parse_compile_commands("[{\"file\": \"x\""));
    const auto empty = check::parse_compile_commands(" [ ] ");
    REQUIRE_OK(empty);
    CHECK(empty->empty());
}

TEST_CASE("check: splitting command lines") {
    CHECK_EQ(check::split_command(R"(c++ -DA='x y' "-DB=\"q\"" a\ b.cpp)", false),
             (std::vector<std::string>{"c++", "-DA=x y", "-DB=\"q\"", "a b.cpp"}));
    CHECK_EQ(check::split_command(R"(cl.exe /DA="x y" C:\src\a.cpp "C:\Program Files\x")", true),
             (std::vector<std::string>{"cl.exe", "/DA=x y", R"(C:\src\a.cpp)", R"(C:\Program Files\x)"}));
    CHECK_EQ(check::split_command(R"(cl "-DQ=\"v\"")", true), (std::vector<std::string>{"cl", "-DQ=\"v\""}));
}

TEST_CASE("check: syntax-only commands") {
    const auto gcc = check::syntax_only(
        {"/usr/bin/c++", "-DX", "-MD", "-MT", "o", "-MF", "o.d", "-o", "a.o", "-c", "/s/a.cpp"}, "/stamps/k.d");
    CHECK_EQ(gcc, (std::vector<std::string>{"/usr/bin/c++", "-fsyntax-only", "-MD", "-MF", "/stamps/k.d", "-DX", "-c",
                                            "/s/a.cpp"}));
    const auto msvc = check::syntax_only({"C:/VC/bin/cl.exe", "/nologo", "/FoCMakeFiles/a.obj", "/c", "a.cpp"}, "x.d");
    CHECK_EQ(msvc, (std::vector<std::string>{"C:/VC/bin/cl.exe", "/Zs", "/nologo", "/c", "a.cpp"}));
    // Precompiled headers: the PCH file may not exist yet, the header does.
    const auto clang =
        check::syntax_only({"/usr/bin/clang++", "-Xclang", "-include-pch", "-Xclang", "/b/cmake_pch.hxx.pch", "-Xclang",
                            "-include", "-Xclang", "/b/cmake_pch.hxx", "-c", "/s/a.cpp"},
                           "k.d");
    CHECK_EQ(clang, (std::vector<std::string>{"/usr/bin/clang++", "-fsyntax-only", "-MD", "-MF", "k.d", "-Xclang",
                                              "-include", "-Xclang", "/b/cmake_pch.hxx", "-c", "/s/a.cpp"}));
    const auto msvc_pch = check::syntax_only(
        {"cl.exe", "/Yucmake_pch.hxx", "/FpCMakeFiles/a.pch", "/FIcmake_pch.hxx", "/c", "a.cpp"}, "x.d");
    CHECK_EQ(msvc_pch, (std::vector<std::string>{"cl.exe", "/Zs", "/FIcmake_pch.hxx", "/c", "a.cpp"}));
    CHECK(check::is_msvc("clang-cl.exe"));
    CHECK(check::is_msvc("/x/CL.EXE"));
    CHECK(!check::is_msvc("/usr/bin/clang++"));
}

TEST_CASE("check: depfiles") {
    CHECK_EQ(check::parse_depfile("a.o: /s/a.cpp \\\n /usr/include/stdio.h \\\n /s/my\\ dir/x.h\n"),
             (std::vector<std::string>{"/s/a.cpp", "/usr/include/stdio.h", "/s/my dir/x.h"}));
    CHECK_EQ(check::parse_depfile("C:/b/a.o: C:/s/a.cpp C:/s/b.h\n"),
             (std::vector<std::string>{"C:/s/a.cpp", "C:/s/b.h"}));
    CHECK(check::parse_depfile("").empty());
}

TEST_CASE("check: nvcc compiles to a throwaway object, Clang's CUDA checks the syntax") {
    const auto nvcc = check::syntax_only(
        {"/usr/local/cuda/bin/nvcc", "-x", "cu", "-c", "k.cu", "-o", "CMakeFiles/k.o", "-MD", "-MT", "x", "-MF", "y.d"},
        "stamps/k.d");
    CHECK_EQ(nvcc, (std::vector<std::string>{"/usr/local/cuda/bin/nvcc", "-MD", "-MF", "stamps/k.d", "-o",
                                             "stamps/k.d.o", "-x", "cu", "-c", "k.cu"}));
    CHECK(check::is_nvcc("C:/CUDA/bin/NVCC.EXE"));
    CHECK(!check::is_nvcc("/usr/bin/clang++"));
    const auto clang = check::syntax_only({"/usr/bin/clang++", "-x", "cuda", "-c", "k.cu", "-o", "k.o"}, "k.d");
    CHECK_EQ(clang, (std::vector<std::string>{"/usr/bin/clang++", "-fsyntax-only", "-MD", "-MF", "k.d", "-x", "cuda",
                                              "-c", "k.cu"}));
}
