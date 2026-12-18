/**
 * @file test_lints.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `[lints]`: parsing, workspace inheritance and the flags each compiler gets.
 */
#include "test.hpp"

#include "cx/buildsys/lints.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace cx;

namespace {

/// A temporary directory that is removed at scope exit.
struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-lints-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

constexpr std::string_view kPackage = "[package]\nname = \"demo\"\n";

Result<Manifest> parse(std::string_view extra) {
    return parse_manifest(std::string{kPackage} + std::string{extra}, std::filesystem::temp_directory_path());
}

/// The setting of one lint, if set.
std::optional<LintsSpec::Setting> setting(const LintsSpec& spec, const std::string& name) {
    const auto it = spec.lints.find(name);
    return it == spec.lints.end() ? std::nullopt : std::optional{it->second};
}

bool has(const std::vector<std::string>& flags, std::string_view flag) { return std::ranges::contains(flags, flag); }

} // namespace

TEST_CASE("lints: parsing levels, lints and compiler flags") {
    const auto m = parse(R"(
[lints]
level = "strict"
deny-warnings = true
conversion = "deny"
unused-parameter = "allow"

[lints.gcc]
flags = ["-Wno-maybe-uninitialized"]

[lints.msvc]
flags = ["/wd4251"]
)");
    REQUIRE_OK(m);
    REQUIRE(m->lints.has_value());
    CHECK(m->lints->level == LintsSpec::Level::Strict);
    CHECK(m->lints->deny_warnings);
    CHECK(setting(*m->lints, "conversion") == LintsSpec::Setting::Deny);
    CHECK(setting(*m->lints, "unused-parameter") == LintsSpec::Setting::Allow);
    CHECK_EQ(m->lints->gcc_flags, std::vector<std::string>{"-Wno-maybe-uninitialized"});
    CHECK_EQ(m->lints->msvc_flags, std::vector<std::string>{"/wd4251"});
    CHECK(m->lints->clang_flags.empty());
    CHECK_EQ(needed_cx_version(*m).second, "[lints]");
}

TEST_CASE("lints: invalid values are errors") {
    CHECK_ERR(parse("[lints]\nlevel = \"loud\"\n"));
    CHECK_ERR(parse("[lints]\nshadow = \"error\"\n"));
    CHECK_ERR(parse("[lints]\nshadow = true\n"));
    CHECK_ERR(parse("[lints]\ndeny-warnings = \"yes\"\n"));
    CHECK_ERR(parse("[lints]\ngcc = [\"-Wx\"]\n"));
    // Without a workspace, `workspace = true` has nothing to refer to.
    CHECK_ERR(parse("[lints]\nworkspace = true\n"));
}

TEST_CASE("lints: an unknown lint name warns and is ignored") {
    const auto before = term::warning_count();
    const auto m = parse("[lints]\nno-such-lint = \"warn\"\nshadow = \"warn\"\n");
    REQUIRE_OK(m);
    CHECK_EQ(term::warning_count(), before + 1);
    CHECK(!m->lints->lints.contains("no-such-lint"));
    CHECK(m->lints->lints.contains("shadow"));
}

TEST_CASE("lints: build.warnings with [lints] is an error, alone it picks the level") {
    const auto both = parse("[build]\nwarnings = false\n\n[lints]\nlevel = \"none\"\n");
    REQUIRE(!both);
    CHECK(both.error().message().find("keep `[lints]`") != std::string::npos);

    const auto off = parse("[build]\nwarnings = false\n");
    REQUIRE_OK(off);
    CHECK(effective_lints(*off).level == LintsSpec::Level::None);
    const auto none = parse("");
    REQUIRE_OK(none);
    CHECK(effective_lints(*none).level == LintsSpec::Level::Default);
    CHECK(lints::is_default_set(effective_lints(*none)));
}

TEST_CASE("lints: the default level is cx's old warning set") {
    const LintsSpec spec;
    using lints::Compiler;
    CHECK_EQ(lints::flags(spec, Compiler::Gcc, true), (std::vector<std::string>{"-Wall", "-Wextra", "-Wpedantic"}));
    CHECK_EQ(lints::flags(spec, Compiler::Clang, false), (std::vector<std::string>{"-Wall", "-Wextra", "-Wpedantic"}));
    CHECK_EQ(lints::flags(spec, Compiler::Msvc, true), std::vector<std::string>{"/W4"});
    CHECK(lints::flags(LintsSpec{.level = LintsSpec::Level::None}, Compiler::Gcc, true).empty());
}

TEST_CASE("lints: levels add portable lints a compiler has") {
    using lints::Compiler;
    const LintsSpec strict{.level = LintsSpec::Level::Strict};
    const auto gcc = lints::flags(strict, Compiler::Gcc, true);
    CHECK(has(gcc, "-Wall"));
    CHECK(has(gcc, "-Wconversion"));
    CHECK(has(gcc, "-Wshadow"));
    CHECK(has(gcc, "-Wnon-virtual-dtor"));
    CHECK(!has(gcc, "-Wold-style-cast")); // pedantic only
    // C++-only lints stay out of C sources.
    CHECK(!has(lints::flags(strict, Compiler::Gcc, false), "-Wnon-virtual-dtor"));
    const auto msvc = lints::flags(strict, Compiler::Msvc, true);
    CHECK(has(msvc, "/W4"));
    CHECK(has(msvc, "/w14244"));
    CHECK(has(msvc, "/w14456"));

    const LintsSpec pedantic{.level = LintsSpec::Level::Pedantic};
    CHECK(has(lints::flags(pedantic, Compiler::Gcc, true), "-Wold-style-cast"));
    CHECK(has(lints::flags(pedantic, Compiler::Gcc, true), "-Wuseless-cast"));
    // GCC-only lints are skipped on Clang; the same name maps to Clang's own flag.
    CHECK(!has(lints::flags(pedantic, Compiler::Clang, true), "-Wuseless-cast"));
    CHECK(has(lints::flags(pedantic, Compiler::Clang, true), "-Wmissing-prototypes"));
}

TEST_CASE("lints: explicit settings win over the level and come after it") {
    using lints::Compiler;
    LintsSpec spec{.level = LintsSpec::Level::Strict};
    spec.lints = {{"shadow", LintsSpec::Setting::Allow},
                  {"unused-variable", LintsSpec::Setting::Deny},
                  {"float-equal", LintsSpec::Setting::Warn}};
    spec.clang_flags = {"-Wno-gnu"};
    const auto gcc = lints::flags(spec, Compiler::Gcc, true);
    CHECK(!has(gcc, "-Wshadow"));
    CHECK(has(gcc, "-Wno-shadow"));
    CHECK(has(gcc, "-Werror=unused-variable"));
    CHECK(has(gcc, "-Wfloat-equal"));
    CHECK(!has(gcc, "-Wno-gnu"));
    CHECK_EQ(lints::flags(spec, Compiler::Clang, true).back(), "-Wno-gnu");
    const auto msvc = lints::flags(spec, Compiler::Msvc, false);
    CHECK(has(msvc, "/wd4456"));
    CHECK(has(msvc, "/we4101"));
    CHECK(has(msvc, "/we4189"));
    CHECK(!lints::is_default_set(spec));
    CHECK_EQ(lints::deny_flag(Compiler::Msvc), "/WX");
    CHECK_EQ(lints::deny_flag(Compiler::Gcc), "-Werror");
}

TEST_CASE("lints: workspace members inherit [workspace.lints]") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "cx.toml", R"([workspace]
members = ["a"]

[workspace.lints]
level = "pedantic"
shadow = "allow"
)"));
    (void)fs::create_directories(dir.path / "a");
    REQUIRE_OK(fs::write_file(dir.path / "a" / "cx.toml", "[package]\nname = \"a\"\n\n[lints]\nworkspace = true\n"));
    const auto member = load_manifest(dir.path / "a");
    REQUIRE_OK(member);
    REQUIRE(member->lints.has_value());
    CHECK(member->lints->level == LintsSpec::Level::Pedantic);
    CHECK(setting(*member->lints, "shadow") == LintsSpec::Setting::Allow);
    const auto root = load_manifest(dir.path);
    REQUIRE_OK(root);
    CHECK_EQ(needed_cx_version(*root).second, "workspace.lints");

    // Other keys next to `workspace = true` are an error, like on dependencies.
    REQUIRE_OK(fs::write_file(dir.path / "a" / "cx.toml",
                              "[package]\nname = \"a\"\n\n[lints]\nworkspace = true\nshadow = \"deny\"\n"));
    CHECK_ERR(load_manifest(dir.path / "a"));
    // A virtual workspace's own [lints] would apply to nothing.
    REQUIRE_OK(fs::write_file(dir.path / "cx.toml", "[workspace]\nmembers = [\"a\"]\n\n[lints]\nlevel = \"none\"\n"));
    const auto virtual_root = load_manifest(dir.path);
    REQUIRE(!virtual_root);
    CHECK(virtual_root.error().message().find("[workspace.lints]") != std::string::npos);
}

TEST_CASE("lints: to_toml writes a table that parses back the same") {
    LintsSpec spec{.level = LintsSpec::Level::Strict, .deny_warnings = true};
    spec.lints = {{"conversion", LintsSpec::Setting::Deny}, {"shadow", LintsSpec::Setting::Allow}};
    spec.gcc_flags = {"-Wno-maybe-uninitialized"};
    const auto m = parse("\n" + lints::to_toml(spec));
    REQUIRE_OK(m);
    REQUIRE(m->lints.has_value());
    CHECK(*m->lints == spec);
}
