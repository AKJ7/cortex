/**
 * @file test_build_script.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for build scripts in C and C++: their result files, dependency files, commands,
 *        pkg-config flags, and the stamps that decide when a script runs again.
 */
#include "test.hpp"

#include "cx/buildsys/build_script.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <system_error>
#include <vector>

using namespace cx;
using std::filesystem::path;

namespace {

struct TempDir {
    path dir;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        dir = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
              std::format("cx-test-build-script-{:x}", rd());
        (void)fs::create_directories(dir);
    }
    ~TempDir() { (void)fs::remove_all(dir); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

} // namespace

TEST_CASE("build_script: a result file's keys") {
    const path root = "/work/pkg";
    const path out = "/work/pkg/target/debug/cx-build-scripts/pkg/out";
    auto r = build_script::parse_output(R"(
sources = ["/work/pkg/target/debug/cx-build-scripts/pkg/out/gen/a.cpp", "src/extra/b.c"]
include-dirs = ["/work/pkg/target/debug/cx-build-scripts/pkg/out", "third_party/inc"]
defines = ["HAVE_THING", "LEVEL=3"]
link-libraries = ["m", "z"]
pkg-config = ["zlib >= 1.2"]
rerun-if-changed = ["config/version.txt"]
rerun-if-env-changed = ["PKG_ROOT"]
warnings = ["using the slow path"]
)",
                                        root, out, "result.toml");
    REQUIRE_OK(r);
    CHECK_EQ(r->sources, (std::vector<path>{out / "gen/a.cpp", root / "src/extra/b.c"}));
    CHECK_EQ(r->include_dirs, (std::vector<path>{out, root / "third_party/inc"}));
    CHECK_EQ(r->defines, (std::vector<std::string>{"HAVE_THING", "LEVEL=3"}));
    CHECK_EQ(r->link_libraries, (std::vector<std::string>{"m", "z"}));
    CHECK_EQ(r->pkg_config, (std::vector<std::string>{"zlib >= 1.2"}));
    CHECK_EQ(r->rerun_if_changed, (std::vector<path>{root / "config/version.txt"}));
    CHECK_EQ(r->rerun_if_env_changed, (std::vector<std::string>{"PKG_ROOT"}));
    CHECK_EQ(r->warnings, (std::vector<std::string>{"using the slow path"}));

    auto empty = build_script::parse_output("", root, out, "result.toml");
    REQUIRE_OK(empty);
    CHECK(empty->sources.empty());
}

TEST_CASE("build_script: a result file's wrong entries are errors") {
    const path root = "/work/pkg";
    const path out = "/work/out";
    const auto error_of = [&](std::string_view text) {
        auto r = build_script::parse_output(text, root, out, "result.toml");
        return r ? std::string{} : r.error().message();
    };
    CHECK(error_of(R"(sources = ["/etc/passwd.c"])").contains("outside the package and `CX_OUT_DIR`"));
    CHECK(error_of(R"(include-dirs = ["../other"])").contains("outside the package"));
    CHECK(error_of(R"(rerun-if-changed = ["/work/pkg/../elsewhere"])").contains("outside the package"));
    CHECK(error_of(R"(sources = ["src/notes.txt"])").contains("isn't a C, C++, CUDA or HIP source"));
    CHECK(error_of(R"(sources = [""])").contains("empty path"));
    CHECK(error_of(R"(defines = ["3D=1"])").contains("isn't `NAME` or `NAME=VALUE`"));
    CHECK(error_of(R"(defines = ["=1"])").contains("isn't `NAME`"));
    CHECK(error_of(R"(link-libraries = ["/usr/lib/libz.a"])").contains("isn't a library name"));
    CHECK(error_of(R"(link-libraries = ["-lz"])").contains("isn't a library name"));
    CHECK(error_of(R"(rerun-if-env-changed = ["A=B"])").contains("isn't a variable name"));
    CHECK(error_of(R"(sources = "a.c")").contains("sources"));
    // Inside CX_OUT_DIR is fine even though it's outside the package.
    CHECK_EQ(error_of(R"(sources = ["/work/out/x.cpp"])"), std::string{});
}

TEST_CASE("build_script: dependency files") {
    CHECK_EQ(build_script::parse_depfile("build-script: /p/build.cpp /inc/cx/build.h \\\n /usr/include/stdio.h\n"),
             (std::vector<path>{"/p/build.cpp", "/inc/cx/build.h", "/usr/include/stdio.h"}));
    CHECK_EQ(build_script::parse_depfile("out: /a\\ b/x.h $$dir/y.h\r\n"), (std::vector<path>{"/a b/x.h", "$dir/y.h"}));
    CHECK(build_script::parse_depfile("nothing here").empty());
}

TEST_CASE("build_script: compile commands for GCC-style compilers and MSVC") {
    const auto gcc = build_script::compile_command("/usr/bin/c++", "/p/build.cpp", "/o/build-script", "/o/include",
                                                   "/o/build-script.d", 20);
    CHECK_EQ(gcc,
             (std::vector<std::string>{path{"/usr/bin/c++"}.string(), "-std=c++20", "-I" + path{"/o/include"}.string(),
                                       "-MD", "-MF", path{"/o/build-script.d"}.string(), "-o",
                                       path{"/o/build-script"}.string(), path{"/p/build.cpp"}.string()}));
    const auto c = build_script::compile_command("cc", "/p/build.c", "/o/b", "/o/i", "/o/b.d", 11);
    CHECK_EQ(c[1], std::string{"-std=c11"});
    CHECK(build_script::msvc_style("C:/VS/bin/cl.exe"));
    CHECK(build_script::msvc_style("clang-cl"));
    CHECK(!build_script::msvc_style("clang++"));
    const auto cl =
        build_script::compile_command("cl.exe", "C:/p/build.cpp", "C:/o/build-script.exe", "C:/o/inc", "C:/o/b.d", 23);
    CHECK(std::ranges::contains(cl, std::string{"/std:c++latest"}));
    CHECK(std::ranges::contains(cl, std::string{"/nologo"}));
    CHECK(std::ranges::none_of(cl, [](const std::string& a) { return a == "-MD"; }));
    const auto cl17 = build_script::compile_command("cl", "C:/p/build.cpp", "C:/o/b.exe", "C:/o/i", "C:/o/b.d", 17);
    CHECK(std::ranges::contains(cl17, std::string{"/std:c++17"}));
}

TEST_CASE("build_script: pkg-config output sorted into settings") {
    const auto flags = build_script::split_pkg_config("-I/usr/include/libpng16 -isystem /opt/inc -DPNG_X=1 -pthread\n",
                                                      "-L/usr/lib -lpng16 -lz -framework CoreFoundation -pthread\n");
    CHECK_EQ(flags.include_dirs, (std::vector<std::string>{"/usr/include/libpng16", "/opt/inc"}));
    CHECK_EQ(flags.defines, (std::vector<std::string>{"PNG_X=1"}));
    CHECK_EQ(flags.flags, (std::vector<std::string>{"-pthread"}));
    CHECK_EQ(flags.link_libraries, (std::vector<std::string>{"png16", "z"}));
    CHECK_EQ(flags.link_flags, (std::vector<std::string>{"-L/usr/lib", "-framework", "CoreFoundation", "-pthread"}));
}

TEST_CASE("build_script: settings join [build] and are remembered") {
    Manifest m;
    m.build.defines = {"OWN"};
    build_script::apply(m, {.script = "/p/build.cpp",
                            .result = "/o/result.toml",
                            .sources = {"/o/out/gen.cpp"},
                            .defines = {"SCRIPT=1"},
                            .flags = {"-pthread"},
                            .include_dirs = {"/o/out"},
                            .link_libraries = {"z"},
                            .link_flags = {"-L/opt/lib"}});
    CHECK_EQ(m.build.defines, (std::vector<std::string>{"OWN", "SCRIPT=1"}));
    CHECK_EQ(m.build.flags, (std::vector<std::string>{"-pthread"}));
    CHECK_EQ(m.build.include_dirs, (std::vector<std::string>{"/o/out"}));
    CHECK_EQ(m.build.link_libraries, (std::vector<std::string>{"z"}));
    CHECK_EQ(m.build.link_flags, (std::vector<std::string>{"-L/opt/lib"}));
    CHECK_EQ(m.script.defines, (std::vector<std::string>{"SCRIPT=1"}));
    // The sources join the library like generated ones.
    PackageLayout layout;
    add_generated_sources(layout, m, "/gen");
    CHECK_EQ(layout.library_sources, (std::vector<path>{"/o/out/gen.cpp"}));
    CHECK(layout.uses_cxx);
    CHECK_EQ(build_script::feature_variable("fast-math"), std::string{"CX_FEATURE_FAST_MATH"});
    CHECK(build_script::header().contains("cx_add_out_source"));
}

TEST_CASE("build_script: a script runs once, and again only when what it depends on changes") {
    const auto compiler = default_c_compiler();
    if (!compiler || build_script::msvc_style(*compiler)) {
        return; // compiling scripts is covered where a GCC-style C compiler exists
    }
    TempDir tmp;
    const auto root = tmp.dir / "pkg";
    REQUIRE_OK(fs::write_file(root / "cx.toml", "[package]\nname = \"pkg\"\nlanguage = \"c\"\n"));
    REQUIRE_OK(fs::write_file(root / "input.txt", "1\n"));
    REQUIRE_OK(fs::write_file(root / "src" / "lib.c", "int lib(void) { return 1; }\n"));
    REQUIRE_OK(fs::write_file(root / "build.c", R"(#include <cx/build.h>
int main(void) {
    char file[4096];
    int runs = 0;
    FILE *f;
    snprintf(file, sizeof file, "%s/runs", cx_env("CX_OUT_DIR"));
    f = fopen(file, "r");
    if (f != NULL) {
        if (fscanf(f, "%d", &runs) != 1) {
            runs = 0;
        }
        fclose(f);
    }
    f = fopen(file, "w");
    fprintf(f, "%d", runs + 1);
    fclose(f);
    cx_write_out("gen/generated.c", "int generated(void) { return 7; }\n");
    cx_add_out_source("gen/generated.c");
    cx_add_define(cx_feature("fast") ? "FAST=1" : "FAST=0");
    cx_add_define(getenv("CX_TEST_SECRET") == NULL ? "CLEAN_ENV=1" : "CLEAN_ENV=0");
    cx_rerun_if_changed("input.txt");
    return 0;
}
)"));
    auto manifest = load_manifest(root);
    REQUIRE_OK(manifest);
    // A variable of cx's own environment the script must not see.
#ifdef _WIN32
    (void)_putenv_s("CX_TEST_SECRET", "1");
#else
    (void)setenv("CX_TEST_SECRET", "1", 1);
#endif
    const auto output_dir = root / "target" / "debug";
    const auto runs = [&] {
        return fs::read_file(output_dir / build_script::kDir / "pkg" / "out" / "runs").value_or("");
    };
    const auto build = [&] {
        Resolution res;
        res.root = *manifest;
        res.root_features = {"fast"};
        auto ran = build_script::run(res, {.profile = "debug", .output_dir = output_dir, .toolchain = {}});
        return ran.transform([&](std::size_t) { return res; });
    };

    auto first = build();
    REQUIRE_OK(first);
    CHECK_EQ(runs(), std::string{"1"});
    CHECK_EQ(first->root.build.defines, (std::vector<std::string>{"FAST=1", "CLEAN_ENV=1"}));
    CHECK_EQ(first->root.script.sources,
             (std::vector<path>{output_dir / build_script::kDir / "pkg" / "out" / "gen" / "generated.c"}));

    // Nothing changed: the stored result is applied, the script doesn't run.
    auto second = build();
    REQUIRE_OK(second);
    CHECK_EQ(runs(), std::string{"1"});
    CHECK_EQ(second->root.build.defines, (std::vector<std::string>{"FAST=1", "CLEAN_ENV=1"}));

    // An unrelated file: still not; the file it named: once more.
    REQUIRE_OK(fs::write_file(root / "src" / "lib.c", "int lib(void) { return 2; }\n"));
    REQUIRE_OK(build());
    CHECK_EQ(runs(), std::string{"1"});
    REQUIRE_OK(fs::write_file(root / "input.txt", "2\n"));
    REQUIRE_OK(build());
    CHECK_EQ(runs(), std::string{"2"});

    // A script that fails is a build error with its output.
    REQUIRE_OK(
        fs::write_file(root / "build.c", "#include <stdio.h>\nint main(void) { puts(\"no luck\"); return 4; }\n"));
    auto failed = build();
    REQUIRE(!failed);
    CHECK(failed.error().message().contains("failed (exit code 4)"));
    CHECK(failed.error().message().contains("no luck"));
    CHECK(failed.error().kind() == ErrorKind::Build);
}
