/**
 * @file test_ninja_gen.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for the Ninja backend: the generated build.ninja, module declarations, quoting
 *        and when a build falls back to CMake.
 */
#include "test.hpp"

#include "cx/buildsys/build.hpp"
#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/ninja_gen.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <variant>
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

std::filesystem::path path_of(const std::string& text) { return std::filesystem::path{text}; }

/// A path as Ninja files spell it (`$`, spaces and colons escaped).
std::string ninja_path_text(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == '$' || c == ' ' || c == ':') {
            out += '$';
        }
        out += c;
    }
    return out;
}

/// Plans the build and writes it as Ninja.
Result<ninja_gen::Output> generate_ninja(const Resolution& res, const std::map<std::string, PackageLayout>& layouts,
                                         const ninja_gen::Settings& s) {
    return build_model::plan(res, layouts, {.unity = s.profile.unity, .warn = false})
        .and_then([&](const build_model::Plan& plan) { return ninja_gen::generate(plan, s); });
}

/// Plans the build and says why the Ninja backend can't build it.
std::optional<std::string> unsupported_of(const Resolution& res, const std::map<std::string, PackageLayout>& layouts,
                                          const Profile& profile, const Toolchain& toolchain,
                                          const ninja_gen::Request& request) {
    auto plan = build_model::plan(res, layouts, {.unity = profile.unity, .warn = false});
    if (!plan) {
        return plan.error().message();
    }
    (void)toolchain;
    return ninja_gen::unsupported(*plan, request);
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
    const auto out = generate_ninja(*res, *layouts, settings(dir.path / "app", debug));
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto app = (dir.path / "app").generic_string();
    const auto util = (dir.path / "util").generic_string();
    const auto build = app + "/target/debug/cx-ninja";
    // The dependency's library: its headers as -isystem, compiled with -fPIC, outside the default build.
    CHECK(n.contains("build obj/cx_util.dir/src/util.cpp.o: cxx " + util + "/src/util.cpp"));
    CHECK(n.contains(
        std::format("-DUTIL_STATIC_DEFINE -I{0}/src -isystem {0}/include -isystem {1}/cx_export/util", util, build)));
    CHECK(n.contains("-g -std=c++20 -fno-diagnostics-color -fPIC"));
    CHECK(n.contains("build " + build + "/deps/libutil.a: archive obj/cx_util.dir/src/util.cpp.o"));
    // The root's library: its own headers with -I, the public dependency's interface, the profile and features.
    CHECK(
        n.contains(std::format("-DAPP_STATIC_DEFINE -DCX_FEATURE_APP_FAST=1 -DTRACE -DUTIL_STATIC_DEFINE -I{}/include "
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

TEST_CASE("ninja_gen: flags of one language, and the C sources' own standard") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"mix\"\nstandard = 23\nc-standard = 11\n[build]\n"
                                            "c-flags = [\"-Wstrict-prototypes\"]\ncxx-flags = [\"-fno-rtti\"]\n"},
                                {"src/a.cpp", "int a() { return 1; }\n"},
                                {"src/b.c", "int b(void) { return 2; }\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = *root;
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto debug = profile("debug");
    debug.c_flags = {"-DONLY_C"};
    debug.cxx_flags = {"-DONLY_CXX"};
    auto s = settings(dir.path, debug);
    s.cc = std_module::Compiler{.program = "/usr/bin/gcc", .kind = std_module::Kind::Gcc, .version = "15.2.0"};
    const auto out = generate_ninja(res, *layouts, s);
    REQUIRE_OK(out);
    // Each source's own command: compile_commands.json has one entry per line group.
    const auto command = [&](std::string_view source) {
        const auto file = out->compile_commands.find(std::format("/src/{}\"", source));
        const auto start = out->compile_commands.rfind('{', file);
        return file == std::string::npos
                   ? std::string{}
                   : out->compile_commands.substr(start, out->compile_commands.find('}', file) - start);
    };
    const auto c = command("b.c");
    const auto cxx = command("a.cpp");
    CHECK(c.contains("-Wstrict-prototypes"));
    CHECK(c.contains("-DONLY_C"));
    CHECK(!c.contains("-DONLY_CXX"));
    CHECK(c.contains("-std=gnu11"));
    CHECK(!c.contains("-fno-rtti"));
    CHECK(cxx.contains("-fno-rtti"));
    CHECK(cxx.contains("-DONLY_CXX"));
    CHECK(cxx.contains("-std=c++23"));
    CHECK(!cxx.contains("-Wstrict-prototypes"));
    CHECK(!out->build_ninja.contains('\x01'));
}

TEST_CASE("ninja_gen: cx check waits for the dependencies CMake builds") {
    TempDir dir;
    auto res = project(dir);
    REQUIRE_OK(res);
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path / "app");
    const auto plain = generate_ninja(*res, *layouts, s);
    REQUIRE_OK(plain);
    CHECK(!plain->build_ninja.contains("cx_cmake_dependencies"));
    // Only dyndep needs Ninja 1.10; asking for less keeps samurai (which reports 1.9) working.
    CHECK(plain->build_ninja.contains("ninja_required_version = 1.7\n"));
    // A configure dependency installs its headers only when CMake builds it, so checking must wait for that.
    s.cmake_build = {"cmake", "--build", "cmake-deps"};
    const auto out = generate_ninja(*res, *layouts, s);
    REQUIRE_OK(out);
    CHECK(out->build_ninja.contains("build cx_cmake_dependencies: cmake_external | cx_always_run"));
    CHECK(out->build_ninja.contains("build cx_check_prepare: phony cx_cmake_dependencies"));
}

TEST_CASE("ninja_gen: a static library comes after every package that uses it") {
    TempDir dir;
    const auto app = dir.path / "app";
    REQUIRE_OK(write(app, {{"cx.toml", "[package]\nname = \"app\"\nversion = \"1.0.0\"\n"
                                       "[dependencies]\n"
                                       "base = { path = \"../base\", targets = [\"base\"] }\n"
                                       "ring = { path = \"../ring\", targets = [\"ring\"] }\n"
                                       "user = { path = \"../user\", targets = [\"user\"] }\n"},
                           {"src/main.cpp", "int main() {}\n"}}));
    const auto manifest = load_manifest(app);
    REQUIRE_OK(manifest);
    Resolution res;
    res.root = *manifest;
    for (const std::string name : {"base", "ring", "user"}) {
        res.root_dependencies.push_back(name);
        ResolvedPackage dep;
        dep.name = name;
        dep.source_dir = dir.path / name;
        dep.kind = ResolvedPackage::Kind::CMake;
        res.packages.push_back(std::move(dep));
    }
    const auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto s = settings(app);
    auto& base = s.external_packages["base"];
    base.libraries = {"/d/libbase.a"};
    base.link_items = {"-lz", "-lm"};
    // Two libraries that use each other: the first one is there twice.
    s.external_packages["ring"].libraries = {"/d/libring.a", "/d/libback.a", "/d/libring.a", "/d/libbase.a"};
    auto& user = s.external_packages["user"];
    user.libraries = {"/d/libuser.a", "/d/libbase.a"};
    user.link_items = {"-lssl", "-lz"};
    const auto out = generate_ninja(res, *layouts, s);
    REQUIRE_OK(out);
    CHECK(out->build_ninja.contains(" /d/libring.a /d/libback.a /d/libring.a /d/libuser.a /d/libbase.a"));
    CHECK(!out->build_ninja.contains("/d/libbase.a /d/libring.a"));
    CHECK(out->build_ninja.contains("libs = -lm -lssl -lz\n"));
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
    const auto out = generate_ninja(*res, *layouts, s);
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
    const auto out = generate_ninja(*res, *layouts, settings(dir.path / "app", release));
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
    const auto out = generate_ninja(res, *layouts, settings(dir.path));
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
    const auto out = generate_ninja(res, *layouts, s);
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
    const auto missing = generate_ninja(res, *layouts, s);
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("`nowhere`"));
}

TEST_CASE("ninja_gen: [[generate]] steps and build-dependencies") {
    TempDir dir;
    const auto app = dir.path / "app";
    const auto tool = dir.path / "embed";
    REQUIRE_OK(
        write(app, {{"cx.toml", "[package]\nname = \"app\"\n[build-dependencies]\nembed = { path = \"../embed\" }\n"
                                "[[generate]]\ncommand = [\"{bin:embed/embed}\", \"data.txt\", \"{out}/data.hpp\"]\n"
                                "inputs = [\"data.txt\"]\noutputs = [\"data.hpp\", \"data.cpp\"]\n"},
                    {"data.txt", "hello\n"},
                    {"src/main.cpp", "#include <data.hpp>\nint main() {}\n"},
                    {"include/app/app.hpp", "int app();\n"}}));
    REQUIRE_OK(write(tool, {{"cx.toml", "[package]\nname = \"embed\"\n"}, {"src/main.cpp", "int main() {}\n"}}));
    auto root = load_manifest(app);
    REQUIRE_OK(root);
    auto tool_manifest = load_manifest(tool);
    REQUIRE_OK(tool_manifest);
    Resolution res;
    res.root = std::move(*root);
    res.root_build_dependencies = {"embed"};
    ResolvedPackage dep;
    dep.name = "embed";
    dep.source_dir = tool;
    dep.manifest = std::move(*tool_manifest);
    res.packages.push_back(std::move(dep));
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto out = generate_ninja(res, *layouts, settings(app));
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto a = app.generic_string();
    const auto build = a + "/target/debug/cx-ninja";
    const auto gen = a + "/target/cx/gen/app";
    // The step runs in the package's root, after the tool is built, and again when its inputs change.
    CHECK(n.contains(std::format("build {0}/data.hpp {0}/data.cpp: generate {1}/data.txt | {2}/cx_tools/embed/embed",
                                 gen, a, build)));
    CHECK(n.contains(std::format("  cmd = cd {0} && {1}/cx_tools/embed/embed data.txt {2}/data.hpp", a, build, gen)));
    CHECK(n.contains("  what = Generating data.hpp for app"));
    // The generators' own target, which a build on Windows builds first; the tool has none.
    CHECK(n.contains(std::format("build cx_gen_app: phony {0}/data.hpp {0}/data.cpp\n", gen)));
    CHECK(generator_targets(res, {"app"}, false) == std::vector<std::string>{"cx_gen_app"});
    CHECK(generator_targets(res, {"embed"}, false).empty());
    res.packages.front().manifest->generators = res.root.generators;
    CHECK(generator_targets(res, {"app"}, false) == std::vector<std::string>{"cx_gen_app", "cx_gen_embed"});
    CHECK(generator_targets(res, {"app"}, true) == std::vector<std::string>{"cx_gen_app"}); // built for the host
    // The tool: outside the default build, without the members' warnings.
    CHECK(n.contains(std::format("build {}/cx_tools/embed/embed: link obj/cx_embed_bin.dir/", build)));
    const auto tool_object = n.find("build obj/cx_embed_bin.dir/");
    REQUIRE(tool_object != std::string::npos);
    const auto tool_flags = n.find("  flags = ", tool_object);
    CHECK(!n.substr(tool_flags, n.find('\n', tool_flags) - tool_flags).contains("-Wall"));
    // Generated sources are library sources; every object waits for the generated files; the
    // generated headers are part of the library's interface.
    CHECK(n.contains(std::format("build obj/cx_app.dir/target/cx/gen/app/data.cpp.o: cxx {}/data.cpp || {}/data.hpp "
                                 "{}/data.cpp",
                                 gen, gen, gen)));
    CHECK(n.contains(std::format("-I{}/src -I{}", a, gen)));
    CHECK(n.contains(std::format("build cx_check_prepare: phony {0}/data.hpp {0}/data.cpp", gen)));
    CHECK(!n.contains(std::format("default {}/cx_tools", build)));

    // A program that isn't in PATH is an error that names the step.
    REQUIRE_OK(write(app, {{"cx.toml", "[package]\nname = \"app\"\n[[generate]]\n"
                                       "command = [\"cx-no-such-generator\"]\noutputs = [\"x.hpp\"]\n"}}));
    auto plain = load_manifest(app);
    REQUIRE_OK(plain);
    Resolution missing;
    missing.root = std::move(*plain);
    auto missing_layouts = build_model::scan_layouts(missing);
    REQUIRE_OK(missing_layouts);
    const auto failed = generate_ninja(missing, *missing_layouts, settings(app));
    REQUIRE(!failed);
    CHECK(failed.error().message().contains("needs `cx-no-such-generator`, which was not found"));
}

TEST_CASE("ninja_gen: test cases are listed when ctest runs") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"tc\"\n[test]\nframework = \"gtest\"\n"},
                                {"src/tc.cpp", "int tc() { return 0; }\n"},
                                {"tests/cases.cpp", "int main() {}\n"},
                                {"tests/plain.cpp", "int main() {}\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto out = generate_ninja(res, *layouts, settings(dir.path));
    REQUIRE_OK(out);
    const auto build = (dir.path / "target" / "debug" / "cx-ninja").generic_string();
    // ctest includes the scripts (CMake's TEST_INCLUDE_FILES); nothing is registered as one test.
    const auto& ctest = out->ctest_file;
    CHECK(ctest.contains(std::format("include([=[{}/cx-test-cases/cx_test_cases-include.cmake]=])", build)));
    CHECK(!ctest.contains("add_test("));
    // First, as CMake writes them, so ctest lists the tests in the same order with either backend.
    CHECK(ctest.starts_with("# Generated by cx (the Ninja backend): the tests ctest runs.\ninclude("));
    std::string script;
    std::string include;
    for (const auto& [file, text] : out->files) {
        if (file.filename() == "cx_test_cases.cmake") {
            script = text;
        } else if (file.filename() == "cx_test_cases-include.cmake") {
            include = text;
        }
    }
    CHECK(script.contains("function(cx_list_test_cases)"));
    CHECK(include.contains(std::format("set(_cx_exe [=[{}/cx_test_cases]=])", build)));
    CHECK(include.contains(std::format("set(_cx_out [=[{}/cx-test-cases/cx_test_cases-Debug.cmake]=])", build)));
    CHECK(include.contains("cx_list_test_cases(FRAMEWORK gtest EXE \"${_cx_exe}\" PROGRAM [=[cases]=] PREFIX "
                           "[=[cases/]=]"));
    // Every test program of the package lists its cases.
    CHECK(ctest.contains("cx_test_plain-include.cmake"));
}

TEST_CASE("ninja_gen: precompiled headers and unity builds, as CMake writes them") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"pch\"\n[build]\n"
                                            "precompiled-headers = [\"<string>\", \"src/common.hpp\"]\n"},
                                {"src/a.cpp", "int a() { return 0; }\n"},
                                {"src/b.cpp", "int b() { return 0; }\n"},
                                {"src/c.cpp", "int c() { return 0; }\n"},
                                {"src/common.hpp", "#pragma once\n"},
                                {"src/main.cpp", "int main() {}\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto build = (dir.path / "target" / "debug" / "cx-ninja").generic_string();
    const auto lib = build + "/CMakeFiles/cx_pch.dir";
    const auto find_file = [](const ninja_gen::Output& o, std::string_view name) {
        for (const auto& [file, text] : o.files) {
            if (file.generic_string().ends_with(name)) {
                return text;
            }
        }
        return std::string{};
    };

    // GCC: the .gch next to the header; the static library's header serves the program, with -fPIC.
    const auto gcc = generate_ninja(res, *layouts, settings(dir.path));
    REQUIRE_OK(gcc);
    const auto& g = gcc->build_ninja;
    CHECK(g.contains(std::format("build {0}/cmake_pch.hxx.gch: cxx {0}/cmake_pch.hxx.cxx | {0}/cmake_pch.hxx", lib)));
    CHECK(g.contains(std::format("-Winvalid-pch -x c++-header -include {}/cmake_pch.hxx", lib)));
    CHECK(g.contains(std::format("build obj/cx_pch.dir/src/a.cpp.o: cxx {0}/src/a.cpp | {1}/cmake_pch.hxx "
                                 "{1}/cmake_pch.hxx.gch",
                                 dir.path.generic_string(), lib)));
    CHECK(g.contains(std::format("-Wpedantic -O -fPIC -Winvalid-pch -include {}/cmake_pch.hxx", lib)));
    CHECK_EQ(find_file(*gcc, "cx_pch.dir/cmake_pch.hxx"),
             std::format("/* generated by CMake */\n\n#pragma GCC system_header\n#ifdef __cplusplus\n#include "
                         "<string>\n#include \"{}/src/common.hpp\"\n#endif // __cplusplus\n",
                         dir.path.generic_string()));
    CHECK(!g.contains("cx_pch_bin.dir/cmake_pch"));

    // Clang: -emit-pch, and -include-pch for the users.
    auto clang_settings = settings(dir.path);
    clang_settings.cxx = std_module::Compiler{.program = "/usr/bin/clang++", .kind = std_module::Kind::Clang};
    const auto clang = generate_ninja(res, *layouts, clang_settings);
    REQUIRE_OK(clang);
    CHECK(clang->build_ninja.contains(std::format("-Winvalid-pch -fpch-instantiate-templates -Xclang -emit-pch -Xclang "
                                                  "-include -Xclang {}/cmake_pch.hxx -x c++-header",
                                                  lib)));
    CHECK(clang->build_ninja.contains(std::format(
        "-Winvalid-pch -Xclang -include-pch -Xclang {0}/cmake_pch.hxx.pch -Xclang -include -Xclang {0}/cmake_pch.hxx",
        lib)));
    // AppleClang: as CMake, without -fpch-instantiate-templates.
    auto apple_settings = settings(dir.path);
    apple_settings.cxx = std_module::Compiler{.program = "/usr/bin/clang++", .kind = std_module::Kind::AppleClang};
    const auto apple = generate_ninja(res, *layouts, apple_settings);
    REQUIRE_OK(apple);
    CHECK(apple->build_ninja.contains(
        std::format("-Winvalid-pch -Xclang -emit-pch -Xclang -include -Xclang {}/cmake_pch.hxx -x c++-header", lib)));
    CHECK(!apple->build_ninja.contains("-fpch-instantiate-templates"));

    // Unity: batches of `unity-batch-size` sources, per target.
    auto unity = profile("ci");
    unity.unity = true;
    unity.unity_batch_size = 2;
    const auto batched = generate_ninja(res, *layouts, settings(dir.path, unity));
    REQUIRE_OK(batched);
    CHECK(batched->build_ninja.contains(
        std::format("cxx {}/Unity/unity_0_cxx.cxx | {}/cmake_pch.hxx {}/cmake_pch.hxx.gch", lib, lib, lib)));
    CHECK(batched->build_ninja.contains(std::format("cxx {}/Unity/unity_1_cxx.cxx", lib)));
    CHECK(!batched->build_ninja.contains("src/a.cpp.o"));
    const auto first = find_file(*batched, "cx_pch.dir/Unity/unity_0_cxx.cxx");
    CHECK(first.starts_with("/* generated by CMake */\n\n/* NOLINTNEXTLINE(bugprone-suspicious-include,"
                            "misc-include-cleaner) */\n#include \""));
    CHECK(first.contains("/src/a.cpp\"\n\n"));
    CHECK(first.contains("/src/b.cpp\"\n\n"));
    CHECK(!first.contains("/src/c.cpp"));
    CHECK(batched->build_ninja.contains(std::format("cxx {}/CMakeFiles/cx_pch_bin.dir/Unity/unity_0_cxx.cxx", build)));
}

TEST_CASE("ninja_gen: a target's cmake-defines, translated") {
#ifdef __APPLE__
    constexpr std::string_view host_system = "Darwin";
#else
    constexpr std::string_view host_system = "Linux";
#endif
    // Only another processor of the host's system is translated.
    const auto flags = ninja_gen::target_flags({{"CMAKE_SYSTEM_NAME", std::string{host_system}},
                                                {"CMAKE_SYSTEM_PROCESSOR", "aarch64"},
                                                {"CMAKE_C_COMPILER_TARGET", "aarch64-linux-musl"},
                                                {"CMAKE_CXX_COMPILER_TARGET", "aarch64-linux-musl"},
                                                {"CMAKE_CXX_FLAGS_INIT", "-mcpu=cortex-a53  -O2"},
                                                {"CMAKE_EXE_LINKER_FLAGS_INIT", "-fuse-ld=lld"}});
    REQUIRE(std::holds_alternative<ninja_gen::TargetFlags>(flags));
    const auto& t = std::get<ninja_gen::TargetFlags>(flags);
    CHECK(t.cross);
    CHECK_EQ(t.compiler_target, std::string{"aarch64-linux-musl"});
    CHECK_EQ(t.flags_init.find(Language::Cxx)->second, (std::vector<std::string>{"-mcpu=cortex-a53", "-O2"}));
    CHECK_EQ(t.exe_linker_flags_init, (std::vector<std::string>{"-fuse-ld=lld"}));
    // Anything else, another system, or quoting go to CMake.
    const auto other = ninja_gen::target_flags({{"ANDROID_ABI", "arm64-v8a"}});
    REQUIRE(std::holds_alternative<std::string>(other));
    CHECK(std::get<std::string>(other).contains("`ANDROID_ABI`"));
    CHECK(std::holds_alternative<std::string>(ninja_gen::target_flags({{"CMAKE_SYSTEM_NAME", "Android"}})));
    CHECK(std::holds_alternative<std::string>(ninja_gen::target_flags({{"CMAKE_C_FLAGS_INIT", "-DX=\"a b\""}})));

    // Clang gets --target= when compiling and linking; the init flags come first.
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"x\"\n"}, {"src/main.cpp", "int main() {}\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path);
    s.cxx = std_module::Compiler{.program = "/usr/bin/clang++", .kind = std_module::Kind::Clang};
    s.target = t;
    const auto out = generate_ninja(res, *layouts, s);
    REQUIRE_OK(out);
    CHECK(out->build_ninja.contains("-mcpu=cortex-a53 -O2 -g -std=c++23 --target=aarch64-linux-musl"));
    CHECK(out->build_ninja.contains("ldflags = --target=aarch64-linux-musl -mcpu=cortex-a53 -O2 -g -fuse-ld=lld"));
}

TEST_CASE("ninja_gen: the artifact cache, keyed by cx") {
    TempDir dir;
    auto res = project(dir);
    REQUIRE_OK(res);
    // A registry dependency with a locked checksum is cacheable.
    res->packages.front().declaration.kind = Dependency::Kind::Registry;
    res->lockfile.packages.push_back(
        {.name = "util", .version = "2.0.0", .source = "registry+https://r.example", .checksum = "sha256:00"});
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path / "app");
    s.artifact_cache = dir.path / "cache" / "artifacts";
    const auto miss = generate_ninja(*res, *layouts, s);
    REQUIRE_OK(miss);
    const auto artifacts = (dir.path / "cache" / "artifacts").generic_string();
    // Built here, stored once something links it; the listing is for the remote store.
    const auto store = miss->build_ninja.find("store_artifact " + (dir.path / "app").generic_string());
    REQUIRE(store != std::string::npos);
    const auto marker_start = miss->build_ninja.rfind("build " + artifacts + "/util-", store);
    REQUIRE(marker_start != std::string::npos);
    const auto entry = miss->build_ninja.substr(
        marker_start + 6, miss->build_ninja.find("/cx-artifact.ok", marker_start) - marker_start - 6);
    CHECK(miss->build_ninja.contains("|| " + entry + "/cx-artifact.ok"));
    CHECK(miss->build_ninja.contains("build obj/cx_util.dir/src/util.cpp.o"));
    bool listed = false;
    for (const auto& [file, text] : miss->files) {
        listed = listed || (file.filename() == "cx-artifacts.txt" && text == entry + "\n");
    }
    CHECK(listed);
    // Another compiler is another key.
    auto clang = s;
    clang.cxx = std_module::Compiler{.program = "/usr/bin/clang++", .kind = std_module::Kind::Clang, .version = "21"};
    CHECK(ninja_gen::toolchain_identity(clang) != ninja_gen::toolchain_identity(s));
    // So are other flags from the environment or a toolchain file, which CMake reports.
    auto flagged = s;
    flagged.cmake_toolchain = cmake_external::Toolchain{};
    flagged.cmake_toolchain->compile_flags[Language::Cxx] = {"-D_GLIBCXX_ASSERTIONS"};
    CHECK(ninja_gen::toolchain_identity(flagged) != ninja_gen::toolchain_identity(s));
    // A complete entry is used instead of compiling.
    REQUIRE_OK(write(path_of(entry), {{"cx-artifact.ok", ""}, {"library.a", "!<arch>\n"}}));
    const auto hit = generate_ninja(*res, *layouts, s);
    REQUIRE_OK(hit);
    CHECK(!hit->build_ninja.contains("obj/cx_util.dir/src/util.cpp.o"));
    CHECK(hit->build_ninja.contains("build cx_util: phony " + entry + "/library.a"));
    CHECK(hit->build_ninja.contains(entry + "/library.a"));
}

TEST_CASE("ninja_gen: P1689 scans, the dyndep file and module maps") {
    TempDir dir;
    const auto d = dir.path.generic_string();
    // shapes.o provides `shapes` and imports `shapes:detail` (from detail.o); main.o imports `shapes` and `std`.
    REQUIRE_OK(write(dir.path, {{"shapes.ddi", std::format(R"({{"rules": [{{"primary-output": "{0}/shapes.o",
                         "provides": [{{"logical-name": "shapes", "is-interface": true}}],
                         "requires": [{{"logical-name": "shapes:detail"}}]}}], "version": 1}})",
                                                           d)},
                                {"detail.ddi", std::format(R"({{"rules": [{{"primary-output": "{0}/detail.o",
                         "provides": [{{"logical-name": "shapes:detail", "is-interface": true}}]}}]}})",
                                                           d)},
                                {"main.ddi", std::format(R"({{"rules": [{{"primary-output": "{0}/main.o",
                         "requires": [{{"logical-name": "shapes"}}, {{"logical-name": "std"}}]}}]}})",
                                                         d)}}));
    ninja_gen::CollateOptions options{
        .dyndep = dir.path / "cx-modules.dd",
        .bmi_dir = dir.path / "modules",
        .gcc = false,
        .prebuilt = {{"std", "/cache/std.pcm"}},
        .scans = {dir.path / "shapes.ddi", dir.path / "detail.ddi", dir.path / "main.ddi"}};
    REQUIRE_OK(ninja_gen::collate(options));
    const auto dd = fs::read_file(dir.path / "cx-modules.dd");
    REQUIRE_OK(dd);
    CHECK(dd->starts_with("ninja_dyndep_version = 1\n"));
    CHECK(dd->contains(std::format(
        "build {0}/shapes.o | {0}/modules/shapes.pcm: dyndep | {0}/modules/shapes-detail.pcm", ninja_path_text(d))));
    // An importer depends on what it reaches through other modules too.
    CHECK(dd->contains(std::format("build {0}/main.o: dyndep | {0}/modules/shapes.pcm {0}/modules/shapes-detail.pcm "
                                   "/cache/std.pcm",
                                   ninja_path_text(d))));
    const auto main_map = fs::read_file(dir.path / "main.o.modmap");
    REQUIRE_OK(main_map);
    CHECK(main_map->contains("-fmodule-file=shapes=" + d + "/modules/shapes.pcm\n"));
    CHECK(main_map->contains("-fmodule-file=shapes:detail=" + d + "/modules/shapes-detail.pcm\n"));
    CHECK(main_map->contains("-fmodule-file=std=/cache/std.pcm\n"));
    const auto shapes_map = fs::read_file(dir.path / "shapes.o.modmap");
    REQUIRE_OK(shapes_map);
    CHECK(shapes_map->contains("-fmodule-output=" + d + "/modules/shapes.pcm\n"));
    // GCC: mapper lines.
    options.gcc = true;
    REQUIRE_OK(ninja_gen::collate(options));
    const auto gcc_map = fs::read_file(dir.path / "main.o.modmap");
    REQUIRE_OK(gcc_map);
    CHECK(gcc_map->contains("shapes " + d + "/modules/shapes.gcm\n"));
    // A module nothing provides, and one provided twice.
    REQUIRE_OK(write(dir.path, {{"lost.ddi", std::format(R"({{"rules": [{{"primary-output": "{0}/lost.o",
                                   "requires": [{{"logical-name": "nowhere"}}]}}]}})",
                                                         d)}}));
    options.scans.push_back(dir.path / "lost.ddi");
    const auto missing = ninja_gen::collate(options);
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("`nowhere`"));
    options.scans = {dir.path / "shapes.ddi", dir.path / "shapes.ddi"};
    const auto twice = ninja_gen::collate(options);
    REQUIRE(!twice);
    CHECK(twice.error().message().contains("provide the module `shapes`"));

    // The build: a scan and a dyndep compile per C++20 source, one collate step.
    REQUIRE_OK(write(dir.path / "pkg", {{"cx.toml", "[package]\nname = \"m\"\nstandard = 23\n"},
                                        {"src/shapes.cppm", "export module shapes;\n"},
                                        {"src/main.cpp", "import shapes;\nint main() {}\n"}}));
    auto root = load_manifest(dir.path / "pkg");
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path / "pkg");
    s.cxx = std_module::Compiler{.program = "/usr/bin/clang++", .kind = std_module::Kind::Clang, .version = "21.1.8"};
    s.p1689 = true;
    s.cx_program = "/bin/cx";
    s.scan_deps = "/usr/bin/clang-scan-deps";
    const auto out = generate_ninja(res, *layouts, s);
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    CHECK(n.contains("build obj/cx_m.dir/src/shapes.cppm.o.ddi: scan_cxx"));
    CHECK(n.contains("build obj/cx_m.dir/src/shapes.cppm.o: cxx_dyndep"));
    CHECK(n.contains("  dyndep = cx-modules.dd"));
    CHECK(n.contains("ninja_required_version = 1.10\n"));
    CHECK(n.contains("  x = -x c++-module"));
    CHECK(n.contains("@obj/cx_m_bin.dir/src/main.cpp.o.modmap"));
    CHECK(n.contains(
        "build cx-modules.dd | obj/cx_m.dir/src/shapes.cppm.o.modmap obj/cx_m_bin.dir/src/main.cpp.o.modmap: "
        "collate obj/cx_m.dir/src/shapes.cppm.o.ddi obj/cx_m_bin.dir/src/main.cpp.o.ddi"));
    CHECK(n.contains("cmd = /bin/cx __ninja-dyndep --dd cx-modules.dd --bmi-dir"));
    CHECK(n.contains("build cx_check_prepare: phony cx-modules.dd obj/cx_m.dir/src/shapes.cppm.o"));
}

#endif // _WIN32

TEST_CASE("ninja_gen: firmware: freestanding code, the linker script and raw images") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"fw\"\n"},
                                {"src/main.cpp", "int main() {}\n"},
                                {"src/boot.c", "void boot(void) {}\n"},
                                {"memory.x", "MEMORY {}\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path);
    s.cc = s.cxx;
    s.firmware = {
        .freestanding = true, .linker_script = dir.path / "memory.x", .binary_formats = {"elf", "bin", "hex"}};
    s.objcopy = "/opt/arm/bin/arm-none-eabi-objcopy";
    const auto generic = ninja_gen::target_flags({{"CMAKE_SYSTEM_NAME", "Generic"}});
    REQUIRE(std::holds_alternative<ninja_gen::TargetFlags>(generic));
    s.target = std::get<ninja_gen::TargetFlags>(generic);
    const auto out = generate_ninja(res, *layouts, s);
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto output = (dir.path / "target" / "debug").generic_string();
    // C++ sources without exceptions and RTTI, C sources only freestanding.
    CHECK(n.contains("-ffreestanding -fno-exceptions -fno-rtti"));
    const auto c_object = n.find("src/boot.c.o: cc");
    REQUIRE(c_object != std::string::npos);
    const auto c_flags = n.substr(c_object, n.find('\n', n.find("  flags = ", c_object)) - c_object);
    CHECK(c_flags.contains("-ffreestanding"));
    CHECK(!c_flags.contains("-fno-rtti"));
    // The program: no start files, the linker script (a dependency of the link), and its images.
    CHECK(n.contains("-nostartfiles"));
    CHECK(n.contains("-T" + (dir.path / "memory.x").generic_string()));
    // Build lines escape paths (`C$:` on Windows).
    CHECK(n.contains(std::format("build {0}/fw: link", ninja_path_text(output))));
    CHECK(n.contains(" | " + ninja_path_text((dir.path / "memory.x").generic_string())));
    CHECK(n.contains(std::format("build {0}/fw.bin: objcopy {0}/fw", ninja_path_text(output))));
    CHECK(n.contains("  format = ihex"));
    CHECK(n.contains("  command = /opt/arm/bin/arm-none-eabi-objcopy -O $format $in $out"));
}

// MSVC and Windows: the commands are text, so they're checked on every platform.
TEST_CASE("ninja_gen: MSVC on Windows: cl, lib and link, DLLs and their import libraries") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"vec\"\n[lib]\nkind = \"both\"\n[build]\n"
                                            "link-libraries = [\"ws2_32\"]\n"},
                                {"src/vec.cpp", "int v() { return 0; }\n"},
                                {"src/main.cpp", "int main() {}\n"},
                                {"examples/demo.cpp", "int main() {}\n"},
                                {"tests/t.cpp", "int main() {}\n"},
                                {"include/vec/vec.hpp", "int v();\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto s = settings(dir.path);
    s.cxx = std_module::Compiler{.program = "C:/VS/bin/cl.exe", .kind = std_module::Kind::Msvc, .version = "19.44"};
    s.ar = "C:/VS/bin/lib.exe";
    s.windows = true;
    s.cx_program = "C:/cx/cx.exe";
    const auto out = generate_ninja(res, *layouts, s);
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto output = (dir.path / "target" / "debug").generic_string();
    // cl's rules: /showIncludes dependencies, and CMake's MSVC flags.
    CHECK(n.contains("msvc_deps_prefix = Note: including file:"));
    CHECK(n.contains("  command = $run_cxx /nologo /TP $flags /showIncludes /Fo$out /Fd$pdb /FS -c $in"));
    // Windows can't start a command with a leading space, so nothing may expand to one without a launcher.
    CHECK(n.contains("run_cxx = $cxx\n"));
    CHECK(n.contains("  pdb = obj/cx_vec.dir/src/vec.cpp.obj.pdb\n"));
    CHECK(n.contains("  deps = msvc"));
    CHECK(n.contains("/DWIN32 /D_WINDOWS /GR /EHsc /Ob0 /Od /RTC1 -std:c++latest -MDd -Zi"));
    CHECK(n.contains("/W4"));
    CHECK(n.contains("build obj/cx_vec.dir/src/vec.cpp.obj: cxx"));
    CHECK(!n.contains("-fPIC"));
    // `both`: <id>_static.lib, and the DLL with its import library <id>.lib, which programs link.
    CHECK(n.contains(std::format("build {}/vec_static.lib: archive", ninja_path_text(output))));
    CHECK(n.contains(std::format("build {0}/vec.dll | {0}/vec.lib: link", ninja_path_text(output))));
    CHECK(n.contains("/dll /implib:" + output + "/vec.lib"));
    CHECK(n.contains(std::format("build {0}/vec.exe: link obj/cx_vec_bin.dir/src/main.cpp.obj {0}/vec.lib",
                                 ninja_path_text(output))));
    CHECK(n.contains("/debug /INCREMENTAL:NO /subsystem:console"));
    CHECK(n.contains("ws2_32.lib kernel32.lib"));
    // With a toolchain file the flags are CMake's, which has /dll in its link rule instead.
    auto with_file = s;
    with_file.cmake_toolchain = cmake_external::Toolchain{};
    with_file.cmake_toolchain->compile_flags[Language::Cxx] = {"/DWIN32", "-MT"};
    with_file.cmake_toolchain->executable_link_flags = {"/machine:x64", "/subsystem:console"};
    with_file.cmake_toolchain->shared_link_flags = {"/machine:x64"};
    with_file.cmake_toolchain->executable_suffix = ".exe";
    const auto from_file = generate_ninja(res, *layouts, with_file);
    REQUIRE_OK(from_file);
    CHECK(from_file->build_ninja.contains("  ldflags = /dll /machine:x64 /implib:" + output + "/vec.lib"));
    CHECK(from_file->build_ninja.contains("  ldflags = /machine:x64 /subsystem:console"));
    // The example in examples/ gets the DLL copied next to it; the test finds it through PATH.
    CHECK(n.contains(std::format("build {0}/examples/vec.dll: copy_file {0}/vec.dll", ninja_path_text(output))));
    CHECK(n.contains("  command = C:/cx/cx.exe __copy-file $in $out"));
    CHECK(out->ctest_file.contains("ENVIRONMENT_MODIFICATION [=[PATH=path_list_prepend:" + output + "]=]"));
    CHECK(out->install_list.contains("bin\t" + output + "/vec.dll\tbin"));
    // The export header uses __declspec.
    bool declspec = false;
    for (const auto& [file, text] : out->files) {
        declspec = declspec || text.contains("__declspec(dllexport)");
    }
    CHECK(declspec);
    // compile_commands.json has cl's own form.
    CHECK(out->compile_commands.contains("\"/nologo\""));
    CHECK(out->compile_commands.contains("\"/Foobj/cx_vec.dir/src/vec.cpp.obj\""));
}

TEST_CASE("ninja_gen: MSVC's precompiled headers, LTO, reproducible output and module maps") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"p\"\n[build]\nprecompiled-headers = [\"<vector>\"]\n"},
                                {"src/p.cpp", "int p() { return 0; }\n"},
                                {"src/main.cpp", "int main() {}\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    auto release = profile("release");
    release.optimized_base = true;
    release.lto = true;
    release.reproducible = true;
    auto s = settings(dir.path, release);
    s.cxx = std_module::Compiler{.program = "C:/VS/bin/cl.exe", .kind = std_module::Kind::Msvc, .version = "19.44"};
    s.windows = true;
    s.cx_program = "C:/cx/cx.exe";
    s.prefix_maps = {"C:/src=."};
    const auto out = generate_ninja(res, *layouts, s);
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    const auto lib = (dir.path / "target" / "debug" / "cx-ninja" / "CMakeFiles" / "cx_p.dir").generic_string();
    // A program reusing the library's header gets no -fPIC with MSVC.
    CHECK(!n.contains("-fPIC"));
    // /Yc writes the PCH and an object the library links; users read it with /Yu.
    CHECK(n.contains(std::format("build {0}/cmake_pch.hxx.cxx.obj | {0}/cmake_pch.pch: cxx", ninja_path_text(lib))));
    CHECK(n.contains(std::format("/Yc{0}/cmake_pch.hxx /Fp{0}/cmake_pch.pch /FI{0}/cmake_pch.hxx", lib)));
    CHECK(n.contains(std::format("/Yu{0}/cmake_pch.hxx /Fp{0}/cmake_pch.pch /FI{0}/cmake_pch.hxx", lib)));
    CHECK(n.contains(std::format("archive obj/cx_p.dir/src/p.cpp.obj {}/cmake_pch.hxx.cxx.obj", ninja_path_text(lib))));
    // Its users share its program database and link its object, the program reusing the library's header too.
    const auto main_object = n.find("obj/cx_p_bin.dir/src/main.cpp.obj: cxx");
    REQUIRE(main_object != std::string::npos);
    CHECK(n.find(std::format("  pdb = {}/cmake_pch.hxx.cxx.obj.pdb\n", lib), main_object) != std::string::npos);
    CHECK(n.contains(std::format("link obj/cx_p_bin.dir/src/main.cpp.obj {}/cmake_pch.hxx.cxx.obj", ninja_path_text(lib))));
    // IPO and reproducible output, compiling, archiving and linking.
    CHECK(n.contains("-GL /Brepro /experimental:deterministic /pathmap:C:/src=. "));
    CHECK(n.contains("arflags = /LTCG /Brepro"));
    CHECK(n.contains("-INCREMENTAL:NO -LTCG /Brepro"));
    // MSVC's module maps.
    TempDir scans;
    const auto d = scans.path.generic_string();
    REQUIRE_OK(write(scans.path, {{"a.ddi", std::format(R"({{"rules": [{{"primary-output": "{0}/a.obj",
                                     "provides": [{{"logical-name": "a"}}]}}]}})",
                                                        d)},
                                  {"b.ddi", std::format(R"({{"rules": [{{"primary-output": "{0}/b.obj",
                                     "requires": [{{"logical-name": "a"}}]}}]}})",
                                                        d)}}));
    REQUIRE_OK(ninja_gen::collate({.dyndep = scans.path / "x.dd",
                                   .bmi_dir = scans.path / "modules",
                                   .gcc = false,
                                   .msvc = true,
                                   .prebuilt = {},
                                   .scans = {scans.path / "a.ddi", scans.path / "b.ddi"}}));
    const auto a_map = fs::read_file(scans.path / "a.obj.modmap");
    const auto b_map = fs::read_file(scans.path / "b.obj.modmap");
    REQUIRE_OK(a_map);
    REQUIRE_OK(b_map);
    CHECK_EQ(*a_map, "/ifcOutput " + d + "/modules/a.ifc\n");
    CHECK_EQ(*b_map, "/reference a=" + d + "/modules/a.ifc\n");
}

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
    CHECK(!unsupported_of(*res, *layouts, debug, toolchain, {}).has_value());
    // A toolchain file sends the build to CMake; dependencies cx doesn't build don't.
    auto with_system = *res;
    ResolvedPackage zlib;
    zlib.name = "zlib";
    zlib.kind = ResolvedPackage::Kind::System;
    with_system.packages.push_back(zlib);
    // CMake provides it as an external step.
    CHECK(!unsupported_of(with_system, *layouts, debug, toolchain, {}).has_value());
    // A plain CMake dependency is built by CMake as an external step.
    auto with_cmake = *res;
    ResolvedPackage greet;
    greet.name = "greet";
    greet.kind = ResolvedPackage::Kind::CMake;
    with_cmake.packages.push_back(greet);
    CHECK(!unsupported_of(with_cmake, *layouts, debug, toolchain, {}).has_value());
    CHECK(unsupported_of(*res, *layouts, debug, toolchain, {.install_lib = true}).has_value());
    // Toolchain files and cmake-defines cx can't translate don't fall back either: CMake evaluates
    // them (cmake_external::read_toolchain()); target_flags() says which ones need that.
    CHECK(std::holds_alternative<ninja_gen::TargetFlags>(
        ninja_gen::target_flags({{"CMAKE_SYSTEM_PROCESSOR", "aarch64"}})));
    CHECK(std::holds_alternative<std::string>(ninja_gen::target_flags({{"ANDROID_ABI", "arm64-v8a"}})));
    Toolchain managed;
    managed.triple = "aarch64-linux-gnu";
    // Build-dependencies, cross builds included (cx builds them for the host first).
    auto with_tool = *res;
    with_tool.root_build_dependencies = {"util"};
    CHECK(!unsupported_of(with_tool, *layouts, debug, toolchain, {}).has_value());
    managed.cmake_defines = {};
    CHECK(!unsupported_of(with_tool, *layouts, debug, managed, {}).has_value());
    // Coverage builds too; fuzzing needs Clang, and MSVC builds coverage with CMake.
    auto coverage = profile("coverage");
    coverage.coverage = true;
    CHECK(!unsupported_of(*res, *layouts, coverage, toolchain, {}).has_value());
#ifdef _WIN32
    // On Windows, MSVC only.
    CHECK(!ninja_gen::unsupported_compiler({.kind = std_module::Kind::Msvc}).has_value());
    CHECK(ninja_gen::unsupported_compiler({.kind = std_module::Kind::Clang}).has_value());
#else
    CHECK(ninja_gen::unsupported_compiler({.kind = std_module::Kind::Msvc}).has_value());
    CHECK(!ninja_gen::unsupported_compiler({.kind = std_module::Kind::Clang}).has_value());
#endif
    // What a compiler can't do falls back to CMake, which says what to use instead.
    auto thread = profile("tsan");
    thread.sanitizers = {"thread"};
    const auto msvc_tsan = ninja_gen::unsupported_with(thread, {.kind = std_module::Kind::Msvc});
    REQUIRE(msvc_tsan.has_value());
    CHECK(msvc_tsan->contains("address sanitizer"));
    CHECK(!ninja_gen::unsupported_with(thread, {.kind = std_module::Kind::Gcc}).has_value());
    auto fuzz = profile("fuzz");
    fuzz.fuzz = true;
    CHECK(ninja_gen::unsupported_with(fuzz, {.kind = std_module::Kind::Gcc}).has_value());
    CHECK(!ninja_gen::unsupported_with(fuzz, {.kind = std_module::Kind::Clang}).has_value());
    // Modules need the compilers CMake can scan; AppleClang has no named modules.
    CHECK(!ninja_gen::unsupported_modules({.kind = std_module::Kind::Gcc, .version = "14.2.0"}).has_value());
    CHECK(ninja_gen::unsupported_modules({.kind = std_module::Kind::Gcc, .version = "13.3.0"}).has_value());
    CHECK(!ninja_gen::unsupported_modules({.kind = std_module::Kind::Clang, .version = "16.0.6"}).has_value());
    CHECK(ninja_gen::unsupported_modules({.kind = std_module::Kind::Clang, .version = "15.0.7"}).has_value());
    CHECK(!ninja_gen::unsupported_modules({.kind = std_module::Kind::Msvc, .version = "19.34.31933"}).has_value());
    CHECK(ninja_gen::unsupported_modules({.kind = std_module::Kind::Msvc, .version = "19.29.30133"}).has_value());
    const auto apple = ninja_gen::unsupported_modules({.kind = std_module::Kind::AppleClang, .version = "17.0.0"});
    REQUIRE(apple.has_value());
    CHECK(apple->contains("modules"));
}
