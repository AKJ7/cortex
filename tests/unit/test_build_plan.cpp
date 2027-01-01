/**
 * @file test_build_plan.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for the build plan: targets, scoped settings, usage requirements, links and skips,
 *        decided without generating CMake or Ninja text.
 */
#include "test.hpp"

#include "cx/buildsys/build_model.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace cx;
using build_model::Scope;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-plan-{:x}", rd());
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

/// `app` (library, binary, a test, `[[bin]] extra` behind feature `more`) uses `mid` (public,
/// through its headers), which uses `low` privately.
Result<Resolution> chain(const TempDir& dir) {
    const auto app = dir.path / "app";
    const auto mid = dir.path / "mid";
    const auto low = dir.path / "low";
    return write(app, {{"cx.toml", "[package]\nname = \"app\"\n[features]\nmore = []\n[dependencies]\n"
                                   "mid = { path = \"../mid\" }\n[[bin]]\nname = \"extra\"\npath = \"src/extra.cpp\"\n"
                                   "required-features = [\"more\"]\n[build]\ndefines = [\"APP_OWN\"]\n"},
                       {"src/main.cpp", "int main() {}\n"},
                       {"src/extra.cpp", "int main() {}\n"},
                       {"src/app.cpp", "int app() { return 1; }\n"},
                       {"include/app/app.hpp", "#include <mid/mid.hpp>\n"},
                       {"tests/smoke.cpp", "int main() {}\n"}})
        .and_then([&] {
            return write(mid, {{"cx.toml", "[package]\nname = \"mid\"\n[dependencies]\nlow = { path = \"../low\" }\n"
                                           "[build]\ninclude-dirs = [\"extra\"]\nlink-libraries = [\"m\"]\n"},
                               {"src/mid.cpp", "int mid() { return 2; }\n"},
                               {"include/mid/mid.hpp", "int mid();\n"}});
        })
        .and_then([&] {
            return write(low, {{"cx.toml", "[package]\nname = \"low\"\nstandard = 20\n"},
                               {"include/low/low.hpp", "inline int low() { return 3; }\n"}});
        })
        .and_then([&] { return load_manifest(low); })
        .and_then([&](Manifest low_manifest) {
            return load_manifest(mid).and_then([&](Manifest mid_manifest) {
                return load_manifest(app).transform([&](Manifest root) {
                    Resolution res;
                    res.root = std::move(root);
                    res.root_dependencies = {"mid"};
                    ResolvedPackage l;
                    l.name = "low";
                    l.source_dir = low;
                    l.manifest = std::move(low_manifest);
                    res.packages.push_back(std::move(l));
                    ResolvedPackage m;
                    m.name = "mid";
                    m.source_dir = mid;
                    m.manifest = std::move(mid_manifest);
                    m.dependencies = {"low"};
                    res.packages.push_back(std::move(m));
                    return res;
                });
            });
        });
}

template <typename T>
bool has(const std::vector<build_model::Scoped<T>>& list, const T& value, Scope scope) {
    return std::ranges::any_of(list,
                               [&](const build_model::Scoped<T>& s) { return s.value == value && s.scope == scope; });
}

bool has_link(const build_model::PlannedTarget& t, std::string_view id, Scope scope) {
    return std::ranges::any_of(t.settings.links, [&](const build_model::Scoped<build_model::Link>& l) {
        return l.value.name == id && l.scope == scope;
    });
}

} // namespace

TEST_CASE("build plan: targets, kinds, groups and skipped programs") {
    TempDir dir;
    auto res = chain(dir);
    REQUIRE_OK(res);
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    const auto plan = build_model::plan(*res, *layouts, {.warn = false});
    REQUIRE_OK(plan);
    std::vector<std::string> ids;
    for (const auto& t : plan->targets) {
        ids.push_back(t.id);
    }
    // Dependencies first, then the root's library, then its programs.
    CHECK_EQ(ids, (std::vector<std::string>{"cx_low", "cx_mid", "cx_app", "cx_app_bin", "cx_app_bin_extra",
                                            "cx_test_smoke"}));
    const auto low = plan->find("cx_low");
    REQUIRE(low.has_value());
    CHECK(low->get().kind == build_model::TargetKind::InterfaceLibrary);
    CHECK(low->get().group == build_model::Group::OnDemand);
    const auto extra = plan->find("cx_app_bin_extra");
    REQUIRE(extra.has_value());
    REQUIRE(extra->get().skipped.has_value());
    CHECK_EQ(*extra->get().skipped, std::string{"it requires the features \"more\""});
    const auto test = plan->find("cx_test_smoke");
    REQUIRE(test.has_value());
    CHECK(test->get().group == build_model::Group::Tests);
    CHECK_EQ(test->get().test_name, std::string{"smoke"});
}

TEST_CASE("build plan: scopes, usage through public and private links, warnings for members") {
    TempDir dir;
    auto res = chain(dir);
    REQUIRE_OK(res);
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    const auto plan = build_model::plan(*res, *layouts, {.warn = false});
    REQUIRE_OK(plan);
    const auto& app = plan->find("cx_app")->get();
    const auto& mid = plan->find("cx_mid")->get();
    const auto& bin = plan->find("cx_app_bin")->get();
    // `app`'s header includes <mid/mid.hpp>, so mid is public; mid's `low` isn't in its headers.
    CHECK(has_link(app, "cx_mid", Scope::Public));
    CHECK(has_link(mid, "cx_low", Scope::Private));
    // Own settings: static define and export header public, [build] defines private, src private.
    CHECK(has(app.settings.defines, std::string{"APP_STATIC_DEFINE"}, Scope::Public));
    CHECK(has(app.settings.defines, std::string{"APP_OWN"}, Scope::Private));
    CHECK(has(app.settings.includes, build_model::Include{.dir = dir.path / "app" / "src"}, Scope::Private));
    // A dependency's headers are system headers; its [build] include-dirs pass on, not as system.
    CHECK(has(mid.settings.includes, build_model::Include{.dir = dir.path / "mid" / "include", .system = true},
              Scope::Public));
    CHECK(has(mid.settings.includes, build_model::Include{.dir = dir.path / "mid" / "extra"}, Scope::Public));
    // The binary gets app's and mid's interfaces, but not low's: mid links it privately.
    const auto used = build_model::usage(*plan, bin);
    CHECK(std::ranges::contains(used.defines, std::string{"APP_STATIC_DEFINE"}));
    CHECK(std::ranges::contains(used.defines, std::string{"MID_STATIC_DEFINE"}));
    CHECK(!std::ranges::contains(used.defines, std::string{"APP_OWN"}));
    CHECK(std::ranges::contains(used.includes, dir.path / "mid" / "include", &build_model::Include::dir));
    CHECK(!std::ranges::contains(used.includes, dir.path / "low" / "include", &build_model::Include::dir));
    CHECK(!std::ranges::contains(used.includes, dir.path / "app" / "src", &build_model::Include::dir));
    // ...yet links everything: static libraries pass every dependency on.
    const auto closure = build_model::link_closure(*plan, bin);
    CHECK_EQ(closure, (std::vector<std::string>{"cx_app", "cx_mid", "cx_low"}));
    // Members get the warnings and the profile's settings; dependencies don't.
    CHECK(app.settings.warnings == build_model::Warnings::On);
    CHECK(app.profile_settings);
    CHECK(mid.settings.warnings == build_model::Warnings::Off);
    CHECK(!mid.profile_settings);
    // Libraries are position-independent; only the shared one hides its symbols.
    CHECK(app.settings.position_independent);
    CHECK(!app.settings.hidden_visibility);
    // Origins say where a setting comes from.
    const auto own =
        std::ranges::find(app.settings.defines, std::string{"APP_OWN"}, &build_model::Scoped<std::string>::value);
    REQUIRE(own != app.settings.defines.end());
    CHECK(own->origin.starts_with("[build] in `"));
}

TEST_CASE("build plan: shared libraries, precompiled headers, generators and what Ninja can't build") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"vec\"\n[lib]\nkind = \"both\"\n[build]\n"
                                            "precompiled-headers = [\"<vector>\"]\n[[generate]]\n"
                                            "command = [\"gen\", \"{out}/v.hpp\"]\noutputs = [\"v.hpp\"]\n"
                                            "[[resource]]\nfiles = [\"data/*\"]\n"},
                                {"src/vec.cpp", "int v() { return 0; }\n"},
                                {"src/main.cpp", "int main() {}\n"},
                                {"data/x.txt", "x\n"},
                                {"include/vec/vec.hpp", "int v();\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = std::move(*root);
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto plan = build_model::plan(res, *layouts, {.unity = true, .warn = false});
    REQUIRE_OK(plan);
    const auto& shared = plan->find("cx_vec_shared")->get();
    CHECK(shared.kind == build_model::TargetKind::SharedLibrary);
    CHECK(shared.settings.hidden_visibility);
    CHECK(has(shared.settings.defines, std::string{"cx_vec_shared_EXPORTS"}, Scope::Private));
    // One export header per package: the shared library's.
    CHECK_EQ(shared.export_header, std::string{"vec/export.hpp"});
    CHECK(plan->find("cx_vec")->get().export_header.empty());
    // With `both`, the program uses the shared library and builds its own precompiled header.
    const auto& bin = plan->find("cx_vec_bin")->get();
    CHECK(has_link(bin, "cx_vec_shared", Scope::Private));
    CHECK(!bin.reuse_pch_from.has_value());
    CHECK_EQ(bin.precompiled_headers, (std::vector<std::string>{"<vector>"}));
    CHECK(bin.rpath_origin);
    CHECK(bin.unity);
    // The generator, with {out} replaced.
    REQUIRE(plan->generators.size() == 1);
    CHECK_EQ(plan->generators.front().command.back(),
             (res.root.target_dir() / "cx" / "gen" / "vec" / "v.hpp").generic_string());
    // Resources: the header to generate, what goes next to the program, and what `cx install` copies.
    REQUIRE(plan->resource_headers.size() == 1);
    CHECK_EQ(plan->resource_headers.front().package, std::string{"vec"});
    REQUIRE(bin.program_resources.size() == 1);
    CHECK_EQ(bin.program_resources.front().destination, std::string{"x.txt"});
    REQUIRE(plan->installed_resources.size() == 1);
    CHECK_EQ(plan->installed_resources.front().second, std::string{"share/vec"});
    CHECK(plan->unsupported_by_ninja.empty());
}

TEST_CASE("build plan: interface-standard, c-standard and the flags of one language") {
    TempDir dir;
    REQUIRE_OK(write(dir.path, {{"cx.toml", "[package]\nname = \"mix\"\nstandard = 23\ninterface-standard = 17\n"
                                            "c-standard = 11\n[build]\nflags = [\"-fboth\"]\nc-flags = [\"-fc\"]\n"
                                            "cxx-flags = [\"-fcxx\"]\n"},
                                {"src/a.cpp", "int a() { return 1; }\n"},
                                {"src/b.c", "int b(void) { return 2; }\n"},
                                {"src/main.cpp", "int main() {}\n"}}));
    auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    Resolution res;
    res.root = *root;
    auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto plan = build_model::plan(res, *layouts, {.warn = false});
    REQUIRE_OK(plan);
    const auto lib = plan->find("cx_mix");
    REQUIRE(lib.has_value());
    std::vector<std::string> standards;
    for (const auto& s : lib->get().settings.standards) {
        standards.push_back(std::format("{}{} {}", s.value.language == Language::C ? "c" : "c++", s.value.year,
                                        s.scope == Scope::Private ? "private" : "interface"));
    }
    CHECK_EQ(standards, (std::vector<std::string>{"c++23 private", "c++17 interface", "c11 private"}));
    CHECK(has(lib->get().settings.flags, std::string{"-fboth"}, Scope::Private));
    CHECK(has(lib->get().settings.c_flags, std::string{"-fc"}, Scope::Private));
    CHECK(has(lib->get().settings.cxx_flags, std::string{"-fcxx"}, Scope::Private));
    // Importers of a module read its BMI with the standard it was built with.
    REQUIRE_OK(fs::write_file(dir.path / "src" / "m.cppm", "export module m;\n"));
    auto with_module = build_model::scan_layouts(res);
    REQUIRE_OK(with_module);
    const auto refused = build_model::plan(res, *with_module, {.warn = false});
    REQUIRE(!refused);
    CHECK(refused.error().message().contains("package.interface-standard"));
}

TEST_CASE("build plan: a dependency built by CMake that uses a cx package stays with CMake") {
    TempDir dir;
    auto res = chain(dir);
    REQUIRE_OK(res);
    ResolvedPackage greet;
    greet.name = "greet";
    greet.kind = ResolvedPackage::Kind::CMake;
    greet.dependencies = {"mid"};
    res->packages.push_back(greet);
    auto layouts = build_model::scan_layouts(*res);
    REQUIRE_OK(layouts);
    const auto plan = build_model::plan(*res, *layouts, {.warn = false});
    REQUIRE_OK(plan);
    CHECK(std::ranges::contains(plan->external_packages, std::string{"greet"}));
    REQUIRE(!plan->unsupported_by_ninja.empty());
    CHECK(plan->unsupported_by_ninja.front().contains("uses the cx package `mid`"));
}
