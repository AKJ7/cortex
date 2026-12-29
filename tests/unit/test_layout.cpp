/**
 * @file test_layout.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for finding a package's targets from its layout.
 */
#include "test.hpp"

#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <random>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void touch(const TempDir& dir, const std::string& file) { (void)fs::write_file(dir.path / file, "int main() {}\n"); }

Result<PackageLayout> scan(const TempDir& dir, std::string_view extra = "") {
    return fs::write_file(dir.path / "cx.toml", std::format("[package]\nname = \"pkg\"\n{}", extra))
        .and_then([&] { return load_manifest(dir.path); })
        .and_then([](const Manifest& m) { return scan_layout(m); });
}

std::vector<std::string> names(const PackageLayout& layout, Target::Kind kind) {
    std::vector<std::string> out;
    for (const auto* t : layout.of(kind)) {
        out.push_back(t->name);
    }
    return out;
}

} // namespace

TEST_CASE("layout: conventional targets") {
    TempDir dir;
    for (const auto* f : {"src/main.cpp", "src/lib.cpp", "src/detail/x.cpp", "src/bin/tool.cpp",
                          "src/bin/multi/main.cpp", "src/bin/multi/helper.cpp", "examples/demo.cpp",
                          "examples/big/main.cpp", "examples/common/util.cpp", "benches/speed.c", "tests/basic.cpp",
                          "tests/helpers/h.cpp"}) {
        touch(dir, f);
    }
    const auto layout = scan(dir);
    REQUIRE_OK(layout);
    CHECK_EQ(layout->library_sources.size(), 2u);
    CHECK(names(*layout, Target::Kind::Bin) == std::vector<std::string>{"multi", "pkg", "tool"});
    CHECK(names(*layout, Target::Kind::Example) == std::vector<std::string>{"big", "demo"});
    CHECK(names(*layout, Target::Kind::Bench) == std::vector<std::string>{"speed"});
    CHECK(names(*layout, Target::Kind::Test) == std::vector<std::string>{"basic"});
    const auto* multi = layout->find(Target::Kind::Bin, "multi");
    REQUIRE(multi != nullptr);
    CHECK_EQ(multi->sources.size(), 2u);
    CHECK(layout->find(Target::Kind::Bin, "pkg")->is_main);
    CHECK(layout->uses_c);
    CHECK(layout->uses_cxx);
    CHECK(layout->has_library());
}

TEST_CASE("layout: explicit targets") {
    TempDir dir;
    touch(dir, "src/bin/tool.cpp");
    touch(dir, "tools/extra/main.cpp");
    touch(dir, "tools/extra/more.cpp");
    touch(dir, "src/gen.cpp");
    const auto layout = scan(dir, R"(
[features]
cli = []

[[bin]]
name = "tool"
required-features = ["cli"]

[[bin]]
name = "extra"
path = "tools/extra/main.cpp"

[[bin]]
name = "gen"
path = "src/gen.cpp"
)");
    REQUIRE_OK(layout);
    CHECK(names(*layout, Target::Kind::Bin) == std::vector<std::string>{"extra", "gen", "tool"});
    CHECK(layout->find(Target::Kind::Bin, "tool")->required_features == std::vector<std::string>{"cli"});
    CHECK_EQ(layout->find(Target::Kind::Bin, "extra")->sources.size(), 2u);
    // A file claimed by [[bin]] is not a library source.
    CHECK(layout->library_sources.empty());
    CHECK(!layout->has_library());
}

TEST_CASE("layout: duplicate and invalid targets") {
    {
        TempDir dir;
        touch(dir, "src/main.cpp");
        touch(dir, "src/bin/pkg.cpp");
        const auto layout = scan(dir);
        REQUIRE(!layout);
        CHECK(layout.error().message().find("binary `pkg` is defined twice") != std::string::npos);
    }
    {
        TempDir dir;
        touch(dir, "src/bin/tool.cpp");
        touch(dir, "tools/tool.cpp");
        const auto layout = scan(dir, "[[bin]]\nname = \"tool\"\npath = \"tools/tool.cpp\"\n");
        REQUIRE(!layout);
        CHECK(layout.error().message().find("defined twice") != std::string::npos);
    }
    {
        TempDir dir;
        const auto layout = scan(dir, "[[bin]]\nname = \"ghost\"\n");
        REQUIRE(!layout);
        CHECK(layout.error().message().find("has no `path`") != std::string::npos);
    }
    {
        TempDir dir;
        touch(dir, "src/bin/nomain/x.cpp");
        CHECK_ERR(scan(dir));
    }
    {
        TempDir dir;
        touch(dir, "src/bin/bad name.cpp");
        CHECK_ERR(scan(dir));
    }
    TempDir dir;
    CHECK_ERR(scan(dir, "[[bin]]\nname = \"a\"\npath = \"a.cpp\"\n[[bin]]\nname = \"a\"\npath = \"b.cpp\"\n"));
    CHECK_ERR(scan(dir, "[[bin]]\nname = \"a\"\nrequired-features = [\"nope\"]\n"));
    CHECK_ERR(scan(dir, "[lib]\nkind = \"dynamic\"\n"));
    CHECK_ERR(scan(dir, "[bin]\nname = \"x\"\n"));
}

TEST_CASE("layout: executable paths") {
    const Target bin{.kind = Target::Kind::Bin, .name = "a"};
    const Target example{.kind = Target::Kind::Example, .name = "b"};
    const auto suffix = std::string{executable_suffix()};
    CHECK_EQ(executable_path("out", bin), std::filesystem::path{"out"} / ("a" + suffix));
    CHECK_EQ(executable_path("out", example), std::filesystem::path{"out"} / "examples" / ("b" + suffix));
    const Target needs{.kind = Target::Kind::Bin, .name = "c", .required_features = {"x"}};
    CHECK(!features_enabled(needs, {}));
    CHECK(features_enabled(needs, {"x", "y"}));
}

TEST_CASE("layout: multi-file tests") {
    TempDir dir;
    for (const auto* f : {"tests/basic.cpp", "tests/suite/main.cpp", "tests/suite/test_a.cpp", "tests/suite/sub/b.cpp",
                          "tests/helpers/h.cpp", "tests/01-numbered.cpp"}) {
        touch(dir, f);
    }
    const auto layout = scan(dir);
    REQUIRE_OK(layout);
    // helpers/ has no main.cpp, so it only holds helpers; file names stay free-form.
    CHECK(names(*layout, Target::Kind::Test) == std::vector<std::string>{"01-numbered", "basic", "suite"});
    CHECK_EQ(layout->find(Target::Kind::Test, "suite")->sources.size(), 3u);
}

TEST_CASE("layout: module interface units") {
    TempDir dir;
    for (const auto* f : {"src/geom.cppm", "src/detail/shapes.ixx", "src/impl.cpp"}) {
        touch(dir, f);
    }
    const auto layout = scan(dir);
    REQUIRE_OK(layout);
    CHECK_EQ(layout->module_units.size(), 2u);
    CHECK_EQ(layout->library_sources.size(), 1u);
    CHECK(layout->compiles_library());
    CHECK(layout->uses_cxx);
    TempDir only_modules;
    touch(only_modules, "src/m.cppm");
    const auto modules = scan(only_modules);
    REQUIRE_OK(modules);
    CHECK(modules->has_library());
    CHECK(modules->library_sources.empty());
}

TEST_CASE("layout: optional module units only with their features") {
    TempDir dir;
    for (const auto* f : {"include/pkg/pkg.hpp", "src/always.cppm", "modules/pkg.cppm", "modules/sub/part.ixx"}) {
        touch(dir, f);
    }
    const std::string spec = "[features]\nmodule = []\n[lib]\nmodules = { files = [\"modules/**\"], "
                             "required-features = [\"module\"] }\n";
    auto m = fs::write_file(dir.path / "cx.toml", "[package]\nname = \"pkg\"\n" + spec).and_then([&] {
        return load_manifest(dir.path);
    });
    REQUIRE_OK(m);
    auto layout = scan_layout(*m);
    REQUIRE_OK(layout);
    CHECK_EQ(layout->module_units, (std::vector<std::filesystem::path>{m->root / "src/always.cppm"}));
    CHECK_EQ(layout->optional_module_units.size(), 2u);
    auto off = *layout;
    add_optional_module_units(off, *m, {});
    CHECK_EQ(off.module_units.size(), 1u);
    auto on = *layout;
    add_optional_module_units(on, *m, {"module"});
    CHECK_EQ(on.module_units.size(), 3u);
    // src/ for its units, and the outermost directory of the others.
    // (load_manifest() resolves links and Windows' short names in the directory.)
    CHECK_EQ(module_base_dirs(on, m->root), (std::vector<std::filesystem::path>{m->root / "modules", m->root / "src"}));
    CHECK_EQ(needed_cx_version(*m).second, std::string{"lib.modules"});

    // A glob that matches nothing, or something that isn't a module unit, and files in src/.
    CHECK_ERR(scan(dir, "[lib]\nmodules = { files = [\"nowhere/*.cppm\"] }\n"));
    CHECK_ERR(scan(dir, "[lib]\nmodules = { files = [\"include/**\"] }\n"));
    CHECK_ERR(scan(dir, "[lib]\nmodules = { files = [\"src/always.cppm\"] }\n"));
    CHECK_ERR(scan(dir, "[lib]\nmodules = { files = [] }\n"));
    CHECK_ERR(scan(dir, "[lib]\nmodules = { files = [\"../x.cppm\"] }\n"));
    CHECK_ERR(scan(dir, "[lib]\nmodules = { files = [\"modules/*.cppm\"], required-features = [\"nope\"] }\n"));
    // Without required-features, they are always built.
    auto always = fs::write_file(dir.path / "cx.toml",
                                 "[package]\nname = \"pkg\"\n[lib]\nmodules = { files = [\"modules/pkg.cppm\"] }\n")
                      .and_then([&] { return load_manifest(dir.path); });
    REQUIRE_OK(always);
    auto plain = scan_layout(*always);
    REQUIRE_OK(plain);
    add_optional_module_units(*plain, *always, {});
    CHECK_EQ(plain->module_units.size(), 2u);
}

TEST_CASE("layout: fuzz targets, without the corpus") {
    TempDir dir;
    for (const auto* f : {"src/lib.cpp", "fuzz/parse.cpp", "fuzz/big/main.cpp", "fuzz/big/helper.cpp",
                          "fuzz/corpus/parse/seed.cpp", "fuzz/corpus/big/main.cpp"}) {
        touch(dir, f);
    }
    const auto layout = scan(dir, "[[fuzz]]\nname = \"parse\"\nrequired-features = [\"x\"]\n[features]\nx = []\n");
    REQUIRE_OK(layout);
    CHECK(names(*layout, Target::Kind::Fuzz) == std::vector<std::string>{"big", "parse"});
    const auto* parse = layout->find(Target::Kind::Fuzz, "parse");
    REQUIRE(parse != nullptr);
    CHECK(parse->required_features == std::vector<std::string>{"x"});
    CHECK_EQ(layout->find(Target::Kind::Fuzz, "big")->sources.size(), 2u);
    CHECK_EQ(executable_path(dir.path / "target" / "fuzz", *parse).filename().string(),
             std::string{"parse"} + std::string{executable_suffix()});
    CHECK_EQ(to_string(Target::Kind::Fuzz), "fuzz");
    // Duplicate [[fuzz]] names, and one without a source.
    TempDir dup;
    touch(dup, "fuzz/a.cpp");
    CHECK_ERR(scan(dup, "[[fuzz]]\nname = \"a\"\n[[fuzz]]\nname = \"a\"\n"));
    CHECK_ERR(scan(dup, "[[fuzz]]\nname = \"missing\"\n"));
}

TEST_CASE("layout: test frameworks and bench harnesses") {
    TempDir dir;
    for (const auto* f : {"tests/unit.cpp", "tests/smoke.cpp", "benches/parse.cpp"}) {
        touch(dir, f);
    }
    const auto layout = scan(dir, "[test]\nframework = \"catch2\"\n[test.programs.smoke]\nframework = \"none\"\n"
                                  "[[bench]]\nname = \"parse\"\nharness = \"google-benchmark\"\n");
    REQUIRE_OK(layout);
    const auto* unit = layout->find(Target::Kind::Test, "unit");
    const auto* smoke = layout->find(Target::Kind::Test, "smoke");
    const auto* parse = layout->find(Target::Kind::Bench, "parse");
    REQUIRE(unit != nullptr && smoke != nullptr && parse != nullptr);
    CHECK_EQ(unit->harness, std::optional<std::string>{"catch2"});
    CHECK_EQ(smoke->harness, std::optional<std::string>{"none"});
    CHECK_EQ(parse->harness, std::optional<std::string>{"google-benchmark"});
    // A program that doesn't exist is a mistake worth reporting.
    TempDir other;
    touch(other, "tests/unit.cpp");
    CHECK_ERR(scan(other, "[test.programs.nope]\nframework = \"cx\"\n"));
}

TEST_CASE("layout: [[resource]] files and where they go") {
    TempDir dir;
    touch(dir, "src/main.cpp");
    touch(dir, "src/bin/editor.cpp");
    touch(dir, "tests/t.cpp");
    for (const auto* f : {"assets/a.png", "assets/fonts/b.ttf", "config/default.toml", "data/x.txt", "data/y/z.txt",
                          "target/debug/assets/stale.png"}) {
        REQUIRE_OK(fs::write_file(dir.path / f, "x"));
    }
    const auto layout = scan(dir, "[[resource]]\nfiles = [\"assets/**\"]\nto = \"assets\"\n"
                                  "[[resource]]\nfiles = [\"config/default.toml\"]\ntargets = [\"bin:editor\"]\n"
                                  "[[resource]]\nfiles = [\"data\"]\nto = \"share/./data\"\n");
    REQUIRE_OK(layout);
    // Sources are below the manifest's canonical root (macOS' temp dir is a symlink, Windows' a short name).
    const auto root = fs::weakly_canonical(dir.path);
    REQUIRE_OK(root);
    std::vector<std::string> placed;
    for (const auto& r : layout->resources) {
        placed.push_back(std::format("{} <- {} ({})", r.destination,
                                     r.source.lexically_relative(*root).generic_string(), r.entry));
    }
    // The glob's directory is left out, the entry's `to` put in front; a file without wildcards
    // goes to `to` itself, and a directory brings everything below it.
    CHECK_EQ(placed, (std::vector<std::string>{
                         "assets/a.png <- assets/a.png (0)", "assets/fonts/b.ttf <- assets/fonts/b.ttf (0)",
                         "default.toml <- config/default.toml (1)", "share/data/x.txt <- data/x.txt (2)",
                         "share/data/y/z.txt <- data/y/z.txt (2)"}));

    auto m = load_manifest(dir.path);
    REQUIRE_OK(m);
    const auto* editor = layout->find(Target::Kind::Bin, "editor");
    const auto* main = layout->find(Target::Kind::Bin, "pkg");
    const auto* test = layout->find(Target::Kind::Test, "t");
    REQUIRE(editor != nullptr && main != nullptr && test != nullptr);
    CHECK(resource_applies(m->resources[0], *main));
    CHECK(resource_applies(m->resources[0], *test));
    CHECK(resource_applies(m->resources[1], *editor));
    CHECK(!resource_applies(m->resources[1], *main));
}

TEST_CASE("layout: [[resource]] errors") {
    TempDir dir;
    touch(dir, "src/main.cpp");
    REQUIRE_OK(fs::write_file(dir.path / "a/x.txt", "1"));
    REQUIRE_OK(fs::write_file(dir.path / "b/x.txt", "2"));
    // Two files at one place for the same program: both entries named.
    const auto clash = scan(dir, "[[resource]]\nfiles = [\"a/*\"]\n[[resource]]\nfiles = [\"b/*\"]\n");
    REQUIRE(!clash);
    CHECK(clash.error().message().contains("entries 1 and 2 both put a file at `x.txt` (`a/x.txt` and `b/x.txt`)"));
    // ... unless they go to different programs.
    touch(dir, "tests/t.cpp");
    CHECK_OK(scan(dir, "[[resource]]\nfiles = [\"a/*\"]\ntargets = [\"bin:pkg\"]\n"
                       "[[resource]]\nfiles = [\"b/*\"]\ntargets = [\"test:t\"]\n"));
    // A program the package doesn't have.
    const auto missing = scan(dir, "[[resource]]\nfiles = [\"a/*\"]\ntargets = [\"example:demo\"]\n");
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("targets `example:demo`, but package `pkg` has no such program"));
    // A path without wildcards must exist; a glob may match nothing.
    const auto absent = scan(dir, "[[resource]]\nfiles = [\"fonts/main.ttf\"]\n");
    REQUIRE(!absent);
    CHECK(absent.error().message().contains("`fonts/main.ttf` matches nothing"));
    const auto empty = scan(dir, "[[resource]]\nfiles = [\"gen/**\"]\n");
    REQUIRE_OK(empty);
    CHECK(empty->resources.empty());
}
