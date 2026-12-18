/**
 * @file test_ninja_gen.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for the Ninja backend: the generated build.ninja, module declarations, quoting
 *        and when a build falls back to CMake.
 */
#include "test.hpp"

#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/ninja_gen.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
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
               std::format("cx-test-ninja-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Result<void> write(const std::filesystem::path& dir, const std::vector<std::pair<std::string, std::string>>& files) {
    for (const auto& [name, text] : files) {
        if (auto written = fs::write_file(dir / name, text); !written) {
            return written;
        }
    }
    return {};
}

Profile profile(std::string name) {
    Profile p;
    p.name = std::move(name);
    return p;
}

ninja_gen::Settings settings(const std::filesystem::path& root, Profile profile = ::profile("debug")) {
    return ninja_gen::Settings{
        .profile = std::move(profile),
        .build_dir = root / "target" / "debug" / "cx-ninja",
        .output_dir = root / "target" / "debug",
        .cxx = std_module::Compiler{.program = "/usr/bin/g++", .kind = std_module::Kind::Gcc, .version = "15.2.0"},
        .ar = "/usr/bin/ar"};
}

/// A root package `app` (library, binary, test, feature `fast`) using a dependency `util`.
Result<Resolution> project(const TempDir& dir) {
    const auto app = dir.path / "app";
    const auto util = dir.path / "util";
    return write(app, {{"cx.toml", "[package]\nname = \"app\"\nversion = \"1.0.0\"\n[features]\nfast = []\n"
                                   "[dependencies]\nutil = { path = \"../util\", public = true }\n"
                                   "[profile.debug]\nopt-level = 1\ndefines = [\"TRACE\"]\n"},
                       {"src/main.cpp", "int main() {}\n"},
                       {"src/app.cpp", "int app() { return 1; }\n"},
                       {"include/app/app.hpp", "#include <util/util.hpp>\nint app();\n"},
                       {"tests/smoke.cpp", "int main() {}\n"}})
        .and_then([&] {
            return write(util, {{"cx.toml", "[package]\nname = \"util\"\nversion = \"2.0.0\"\nstandard = 20\n"
                                            "[build]\nlink-libraries = [\"m\"]\n"},
                                {"src/util.cpp", "int util() { return 2; }\n"},
                                {"include/util/util.hpp", "int util();\n"}});
        })
        .and_then([&] { return load_manifest(util); })
        .and_then([&](Manifest util_manifest) {
            return load_manifest(app).transform([&](Manifest root) {
                Resolution res;
                res.root = std::move(root);
                res.root_dependencies = {"util"};
                res.root_features = {"fast"};
                ResolvedPackage dep;
                dep.name = "util";
                dep.source_dir = util;
                dep.manifest = std::move(util_manifest);
                res.packages.push_back(std::move(dep));
                return res;
            });
        });
}

} // namespace

// The backend doesn't run on Windows (unsupported() says so first), and these expect POSIX
// output: `lib*.a`, `.so`, paths without drive letters.
#ifndef _WIN32
TEST_CASE("ninja_gen: a library, a binary and a test with a dependency") {
    TempDir dir;
    auto res = project(dir);
    REQUIRE_OK(res);
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    auto debug = profile("debug");
    debug.opt_level = "1";
    debug.defines = {"TRACE"};
    const auto out = ninja_gen::generate(*res, *layouts, settings(dir.path / "app", debug));
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto app = (dir.path / "app").generic_string();
    const auto util = (dir.path / "util").generic_string();
    const auto build = app + "/target/debug/cx-ninja";
    // The dependency's library: its headers as -isystem, compiled with -fPIC, outside the default build.
    CHECK(n.contains("build obj/cx_util.dir/src/util.cpp.o: cxx " + util + "/src/util.cpp"));
    CHECK(n.contains(std::format("-DUTIL_STATIC_DEFINE -isystem {}/include -isystem {}/cx_export/util", util, build)));
    CHECK(n.contains("-g -std=c++20 -fno-diagnostics-color -fPIC"));
    CHECK(n.contains("build " + build + "/deps/libutil.a: archive obj/cx_util.dir/src/util.cpp.o"));
    // The root's library: its own headers with -I, the public dependency's interface, the profile and features.
    CHECK(
        n.contains(std::format("-DAPP_STATIC_DEFINE -DCX_FEATURE_APP_FAST=1 -DUTIL_STATIC_DEFINE -DTRACE -I{}/include "
                               "-I{}/cx_export/app -I{}/src -isystem {}/include",
                               app, build, app, util)));
    CHECK(n.contains("-Wall -Wextra -Wpedantic -O1"));
    // The binary links the root's library, then the dependency's, then its `link-libraries`.
    CHECK(n.contains(std::format("build {}/target/debug/app: link obj/cx_app_bin.dir/src/main.cpp.o "
                                 "{}/target/debug/libapp.a {}/deps/libutil.a",
                                 app, app, build)));
    CHECK(n.contains("  libs = -lm"));
    CHECK(n.contains("build cx_app_bin: phony " + app + "/target/debug/app"));
    // Tests are built in the build tree, only with cx_tests, and listed for ctest.
    CHECK(n.contains("build " + build + "/cx_test_smoke: link"));
    CHECK(n.contains("build cx_tests: phony " + build + "/cx_test_smoke"));
    CHECK(out->ctest_file.contains(std::format("add_test([=[smoke]=] [=[{}/cx_test_smoke]=])", build)));
    CHECK(out->ctest_file.contains(std::format("WORKING_DIRECTORY [=[{}]=]", app)));
    CHECK(n.contains(std::format("default {}/target/debug/libapp.a {}/target/debug/app", app, app)));
    // compile_commands.json lists every object, and the export headers are written.
    CHECK(out->compile_commands.contains("\"file\": \"" + util + "/src/util.cpp\""));
    CHECK(out->install_list.contains("bin\t" + app + "/target/debug/app\tbin"));
    bool header = false;
    for (const auto& [file, text] : out->files) {
        header = header || (file.generic_string() == build + "/cx_export/app/app/export.hpp" &&
                            text.contains("ifdef cx_app_EXPORTS"));
    }
    CHECK(header);
}

TEST_CASE("ninja_gen: [lints] and --deny-warnings reach the members only") {
    TempDir dir;
    auto res = project(dir);
    REQUIRE_OK(res);
    res->root.lints = LintsSpec{.level = LintsSpec::Level::Strict};
    res->root.lints->lints = {{"unused-variable", LintsSpec::Setting::Allow}};
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path / "app");
    s.deny_warnings = true;
    const auto out = ninja_gen::generate(*res, *layouts, s);
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    // GCC's flags for the strict level and the setting, then CMake's COMPILE_WARNING_AS_ERROR.
    CHECK(n.contains("-Wall -Wextra -Wpedantic -Wconversion -Wimplicit-fallthrough -Wnon-virtual-dtor "
                     "-Woverloaded-virtual -Wshadow -Wsign-conversion -Wno-unused-variable -Werror"));
    // The dependency gets none of it.
    const auto util_flags = n.find("build obj/cx_util.dir/src/util.cpp.o");
    REQUIRE(util_flags != std::string::npos);
    const auto flags_line = n.find("  flags = ", util_flags);
    REQUIRE(flags_line != std::string::npos);
    const auto flags = n.substr(flags_line, n.find('\n', flags_line) - flags_line);
    CHECK(!flags.contains("-Wshadow"));
    CHECK(!flags.contains("-Werror"));
}

TEST_CASE("ninja_gen: release builds, sanitizers and LTO") {
    TempDir dir;
    auto res = project(dir);
    REQUIRE_OK(res);
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    auto release = profile("release");
    release.optimized_base = true;
    release.opt_level = "3";
    release.debug = false;
    release.lto = true;
    release.sanitizers = {"address"};
    const auto out = ninja_gen::generate(*res, *layouts, settings(dir.path / "app", release));
    REQUIRE_OK(out);
    CHECK(out->build_ninja.contains("-O3 -DNDEBUG -std=c++20 -fno-diagnostics-color -fsanitize=address "
                                    "-fno-omit-frame-pointer -flto=auto -fno-fat-lto-objects -fPIC"));
    CHECK(out->build_ninja.contains("ldflags = -O3 -DNDEBUG -fsanitize=address -fno-omit-frame-pointer -flto=auto"));
    CHECK(!out->build_ninja.contains(" -O1"));
}

TEST_CASE("ninja_gen: shared libraries") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"vec\"\n[lib]\nkind = \"both\"\n"},
                                {"src/vec.cpp", "int v() { return 0; }\n"},
                                {"src/main.cpp", "int main() {}\n"},
                                {"include/vec/vec.hpp", "int v();\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto out = ninja_gen::generate(res, *layouts, settings(dir.path));
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto output = (dir.path / "target" / "debug").generic_string();
    CHECK(n.contains("build obj/cx_vec_shared.dir/src/vec.cpp.o: cxx"));
    CHECK(n.contains("-Dcx_vec_shared_EXPORTS"));
    CHECK(n.contains("-fPIC -fvisibility=hidden -fvisibility-inlines-hidden"));
    CHECK(n.contains("-shared -Wl,-soname,libvec.so"));
    CHECK(n.contains("build " + output + "/libvec.a: archive"));
    // The binary uses the shared library, found next to it and in ../lib once installed.
    CHECK(n.contains(std::format("link obj/cx_vec_bin.dir/src/main.cpp.o {}/libvec.so", output)));
    CHECK(n.contains("'-Wl,-rpath,$$ORIGIN' '-Wl,-rpath,$$ORIGIN/../lib'"));
    CHECK(out->install_list.contains("bin\t" + output + "/libvec.so\tlib"));
}

TEST_CASE("ninja_gen: modules and import std") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"m\"\nstandard = 23\nimport-std = true\n"},
                                {"src/shapes.cppm", "module;\n#include <cmath>\nexport module shapes;\nimport std;\n"
                                                    "export import :detail;\n"},
                                {"src/detail.cppm", "export module shapes:detail;\n"},
                                {"src/main.cpp", "import shapes;\nint main() {}\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path);
    s.cxx = std_module::Compiler{.program = "/usr/bin/clang++", .kind = std_module::Kind::Clang, .version = "21.1.8"};
    s.std_module = std_module::Built{.identity = "x",
                                     .dir = "/cache/std-modules/x",
                                     .bmis = {{"std", "/cache/std-modules/x/std.pcm"}},
                                     .objects = {"/cache/std-modules/x/std.o"}};
    s.std_standard = 23;
    const auto out = ninja_gen::generate(res, *layouts, s);
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto build = (dir.path / "target" / "debug" / "cx-ninja").generic_string();
    // The interface units produce BMIs; importers depend on every module they reach.
    CHECK(n.contains(std::format("build obj/cx_m.dir/src/shapes.cppm.o | {}/modules/shapes.pcm: cxx_module", build)));
    CHECK(n.contains(std::format("| {}/modules/shapes-detail.pcm /cache/std-modules/x/std.pcm", build)));
    CHECK(n.contains("-fmodule-file=shapes:detail=" + build + "/modules/shapes-detail.pcm"));
    CHECK(n.contains("-fmodule-file=std=/cache/std-modules/x/std.pcm"));
    // The program links the standard library module's object.
    CHECK(n.contains("/cache/std-modules/x/std.o"));
    CHECK(n.contains(
        std::format("build cx_check_prepare: phony {}/modules/shapes.pcm {}/modules/shapes-detail.pcm", build, build)));

    // A module nobody provides is an error that names it.
    REQUIRE_OK(write(dir.path, {{"src/main.cpp", "import nowhere;\nint main() {}\n"}}));
    const auto missing = ninja_gen::generate(res, *layouts, s);
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("`nowhere`"));
}

#endif // _WIN32

TEST_CASE("ninja_gen: module declarations") {
    const auto iface = ninja_gen::scan_modules("// export module fake;\nmodule;\n#include <x>\n"
                                               "export module a.b:part;\nimport std;\nexport import c;\n"
                                               "import :other;\nimport \"h.h\";\nimport <vector>;\n");
    REQUIRE(iface.provides.has_value());
    CHECK_EQ(*iface.provides, std::string{"a.b:part"});
    CHECK(iface.interface);
    CHECK_EQ(iface.imports, (std::vector<std::string>{"std", "c", "a.b:other"}));
    CHECK_EQ(iface.header_units, (std::vector<std::string>{"\"h.h\"", "<vector>"}));

    const auto impl = ninja_gen::scan_modules("module shapes;\nimport std;\nint f() { return 1; }\n");
    CHECK(!impl.provides.has_value());
    CHECK_EQ(impl.imports, (std::vector<std::string>{"shapes", "std"}));

    // Strings, comments and ordinary uses of the words are not declarations.
    const auto none = ninja_gen::scan_modules("const char* s = \"import x;\";\n/* import y; */\nint module = 1;\n"
                                              "auto r = R\"(\nimport z;\n)\";\nvoid f() { import(1); }\n");
    CHECK(!none.provides.has_value());
    CHECK(none.imports.empty());
}

TEST_CASE("ninja_gen: shell quoting and the export header") {
    CHECK_EQ(ninja_gen::shell_quote("-I/usr/include"), std::string{"-I/usr/include"});
    CHECK_EQ(ninja_gen::shell_quote("-DNAME=\"x y\""), std::string{"'-DNAME=\"x y\"'"});
    CHECK_EQ(ninja_gen::shell_quote("it's"), std::string{"'it'\\''s'"});
    CHECK_EQ(ninja_gen::shell_quote(""), std::string{"''"});
    const auto header = ninja_gen::export_header("my_lib", "cx_my_lib_EXPORTS");
    CHECK(header.contains("#ifndef MY_LIB_EXPORT_H"));
    CHECK(header.contains("#ifdef MY_LIB_STATIC_DEFINE"));
    CHECK(header.contains("#    ifdef cx_my_lib_EXPORTS"));
}

TEST_CASE("ninja_gen: backends and what falls back to CMake") {
    CHECK(ninja_gen::parse_backend("auto").value_or(ninja_gen::Backend::CMake) == ninja_gen::Backend::Auto);
    CHECK_ERR(ninja_gen::parse_backend("make"));
    TempDir dir;
    auto res = project(dir);
    REQUIRE_OK(res);
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    const auto debug = profile("debug");
    const Toolchain toolchain;
#ifdef _WIN32
    const auto windows = ninja_gen::unsupported(*res, *layouts, debug, toolchain, {});
    REQUIRE(windows.has_value());
    CHECK_EQ(*windows, std::string{"the Ninja backend doesn't support Windows yet"});
#else
    CHECK(!ninja_gen::unsupported(*res, *layouts, debug, toolchain, {}).has_value());
    // A system dependency, the artifact cache and a toolchain file each send the build to CMake.
    auto with_system = *res;
    ResolvedPackage zlib;
    zlib.name = "zlib";
    zlib.kind = ResolvedPackage::Kind::System;
    with_system.packages.push_back(zlib);
    const auto system = ninja_gen::unsupported(with_system, *layouts, debug, toolchain, {});
    REQUIRE(system.has_value());
    CHECK_EQ(*system, std::string{"dependency `zlib` is a system dependency"});
    CHECK(ninja_gen::unsupported(*res, *layouts, debug, toolchain, {.artifact_cache = true}).has_value());
    Toolchain cross;
    cross.toolchain_file = "/x/toolchain.cmake";
    CHECK(ninja_gen::unsupported(*res, *layouts, debug, cross, {}).has_value());
    auto coverage = profile("coverage");
    coverage.coverage = true;
    CHECK(ninja_gen::unsupported(*res, *layouts, coverage, toolchain, {}).has_value());
    CHECK(ninja_gen::unsupported_compiler({.kind = std_module::Kind::Msvc}).has_value());
    CHECK(!ninja_gen::unsupported_compiler({.kind = std_module::Kind::Clang}).has_value());
#endif
}
