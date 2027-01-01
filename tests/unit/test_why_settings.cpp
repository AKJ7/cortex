/**
 * @file test_why_settings.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of `cx why --define/--flag/--toolchain/--source`: the origin chains of a build's settings.
 */
#include "test.hpp"

#include "cx/buildsys/toolchain.hpp"
#include "cx/commands/why_settings.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/profile.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <system_error>
#include <vector>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// Sets (or unsets) an environment variable and restores it afterwards.
class Env {
public:
    explicit Env(std::string name, const char* value) : name_(std::move(name)) {
        if (const char* old = std::getenv(name_.c_str())) {
            old_ = old;
        }
        set(value);
    }
    ~Env() { set(old_ ? old_->c_str() : nullptr); }
    Env(const Env&) = delete;
    Env& operator=(const Env&) = delete;

private:
    void set(const char* value) {
#ifdef _WIN32
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            ::setenv(name_.c_str(), value, 1);
        } else {
            ::unsetenv(name_.c_str());
        }
#endif
    }
    std::string name_;
    std::optional<std::string> old_;
};

/// The explanations' text, as `cx why` prints it.
std::string text(const std::vector<why_settings::Explanation>& found) { return why_settings::format(found); }

std::vector<why_settings::Explanation> matching(std::vector<why_settings::Explanation> all, std::string_view query,
                                                bool define) {
    std::erase_if(all, [&](const auto& e) { return !why_settings::matches(e.subject, query, define); });
    return all;
}

/// app (root, features default = ["tls"]) depends on dep (a static library with a private
/// define, a link flag and an enabled feature `fast`).
struct Fixture {
    TempDir dir;
    Resolution res;
    std::map<std::string, PackageLayout> layouts;

    explicit Fixture(std::string_view root_extra) {
        term::set_color_mode(term::ColorMode::Never);
        (void)fs::write_file(dir.path / "app" / "cx.toml",
                             std::format("[package]\nname = \"app\"\nstandard = 20\n\n[dependencies]\n"
                                         "dep = {{ path = \"../dep\", features = [\"fast\"] }}\n\n"
                                         "[features]\ndefault = [\"tls\"]\ntls = []\n{}",
                                         root_extra));
        (void)fs::write_file(dir.path / "dep" / "cx.toml",
                             "[package]\nname = \"dep\"\n\n[features]\nfast = []\n\n"
                             "[build]\ndefines = [\"DEP_INTERNAL\"]\nlink-flags = [\"-Wl,--as-needed\"]\n");
        auto app = load_manifest(dir.path / "app");
        auto dep = load_manifest(dir.path / "dep");
        if (!app || !dep) {
            return;
        }
        res.root = *app;
        res.root_dependencies = {"dep"};
        res.root_features = {"default", "tls"};
        ResolvedPackage p;
        p.name = "dep";
        p.declaration = res.root.dependencies.front();
        p.manifest = *dep;
        p.features = {"fast"};
        res.packages.push_back(std::move(p));
        layouts["app"] = PackageLayout{};
        PackageLayout dep_layout;
        dep_layout.library_sources = {dir.path / "dep" / "src" / "dep.cpp"};
        layouts["dep"] = std::move(dep_layout);
    }

    [[nodiscard]] why_settings::Context context(const Profile& profile) const {
        return {.resolution = res, .layouts = layouts, .profile = profile, .compilers = {lints::Compiler::Gcc}};
    }
};

} // namespace

TEST_CASE("why settings: a profile's sanitizers through `inherits`") {
    Fixture f("\n[profile.asan]\ninherits = \"debug\"\nsanitizers = [\"address\", \"undefined\"]\n\n"
              "[profile.ci]\ninherits = \"asan\"\ndefines = [\"CI=1\"]\n");
    REQUIRE(!f.res.root.name.empty());
    auto profile = resolve_profile(f.res.root, "ci");
    REQUIRE_OK(profile);
    const auto context = f.context(*profile);
    CHECK_EQ(text(matching(why_settings::all_flags(context), "-fsanitize=address", false)),
             std::string{"-fsanitize=address,undefined\n"
                         "  set by [profile.asan] sanitizers = [\"address\", \"undefined\"]  (cx.toml:14)\n"
                         "    inherited by [profile.ci] inherits = \"asan\"  (cx.toml:17)\n"
                         "  applies to: every package (members and dependencies)\n"});
    // The profile's own defines reach the members only.
    CHECK_EQ(text(matching(why_settings::all_defines(context), "CI", true)),
             std::string{"CI=1\n"
                         "  set by [profile.ci] defines = [\"CI=1\"]  (cx.toml:18)\n"
                         "  applies to: the members' own code (`app`)\n"});
    // Debug info comes from CMake's Debug build type, which `ci` builds on through `asan`.
    CHECK_EQ(text(matching(why_settings::all_flags(context), "-g", false)),
             std::string{"-g\n"
                         "  set by CMake's default flags for the Debug build type (CMAKE_CXX_FLAGS_DEBUG)\n"
                         "    chosen by profile `debug`  (built in)\n"
                         "    inherited by [profile.asan] inherits = \"debug\"  (cx.toml:13)\n"
                         "    inherited by [profile.ci] inherits = \"asan\"  (cx.toml:17)\n"
                         "  applies to: every package (members and dependencies)\n"});
    // NDEBUG only in release builds; the built-in fuzz profile sets its own sanitizers.
    CHECK(matching(why_settings::all_defines(context), "NDEBUG", true).empty());
    auto fuzz = resolve_profile(f.res.root, "fuzz");
    REQUIRE_OK(fuzz);
    const auto fuzz_flags = text(matching(why_settings::all_flags(f.context(*fuzz)), "-fsanitize", false));
    CHECK(fuzz_flags.contains("-fsanitize=address,undefined\n  set by the built-in profile `fuzz`  (built in)\n"));
    CHECK(fuzz_flags.contains("-fsanitize=fuzzer-no-link\n"));
}

TEST_CASE("why settings: feature defines, with what enabled them") {
    Fixture f("");
    REQUIRE(!f.res.root.name.empty());
    auto profile = resolve_profile(f.res.root, "release");
    REQUIRE_OK(profile);
    const auto context = f.context(*profile);
    CHECK_EQ(text(matching(why_settings::all_defines(context), "CX_FEATURE_APP_TLS", true)),
             std::string{"CX_FEATURE_APP_TLS=1\n"
                         "  set by feature `tls` of `app`  (cx.toml:10)\n"
                         "    enabled by its own feature `default` (default = [\"tls\"])\n"
                         "  applies to: the programs of `app`\n"});
    const auto ndebug = text(matching(why_settings::all_defines(context), "NDEBUG", true));
    CHECK(ndebug.contains("    chosen by profile `release`  (built in)\n"));
}

TEST_CASE("why settings: a dependency's defines and flags, public and private") {
    Fixture f("");
    REQUIRE(!f.res.root.name.empty());
    auto profile = resolve_profile(f.res.root, "debug");
    REQUIRE_OK(profile);
    const auto context = f.context(*profile);
    const auto dep_toml = (f.dir.path / "dep" / "cx.toml").generic_string();
    // A feature enabled by the root's declaration: public, so it reaches the root too.
    CHECK_EQ(text(matching(why_settings::all_defines(context), "CX_FEATURE_DEP_FAST", true)),
             std::format("CX_FEATURE_DEP_FAST=1\n"
                         "  set by feature `fast` of `dep`  ({}:5)\n"
                         "    enabled by the declaration in [dependencies] of app (`features = [\"fast\"]`)\n"
                         "  applies to: `dep` and what uses its library (`app`)\n",
                         dep_toml));
    // [build] defines stay private; the static library's define is public.
    const auto internal = matching(why_settings::all_defines(context), "DEP_INTERNAL", true);
    REQUIRE(internal.size() == 1);
    CHECK_EQ(internal.front().packages, std::vector<std::string>{"dep"});
    CHECK_EQ(internal.front().steps.front().location, std::format("{}:8", dep_toml));
    const auto statics = matching(why_settings::all_defines(context), "DEP_STATIC_DEFINE", true);
    REQUIRE(statics.size() == 1);
    CHECK_EQ(statics.front().packages, (std::vector<std::string>{"app", "dep"}));
    // Link flags are public; the standard is the package's own.
    const auto link = matching(why_settings::all_flags(context), "-Wl,--as-needed", false);
    REQUIRE(link.size() == 1);
    CHECK_EQ(link.front().packages, (std::vector<std::string>{"app", "dep"}));
    const auto standard = text(matching(why_settings::all_flags(context), "-std=c++20", false));
    CHECK(standard.contains("  set by package.standard = 20 of `app`  (cx.toml:3)\n"));
    // Warnings reach the members only.
    const auto wall = matching(why_settings::all_flags(context), "-Wall", false);
    REQUIRE(wall.size() == 1);
    CHECK_EQ(wall.front().packages, std::vector<std::string>{"app"});
}

TEST_CASE("why settings: --source names the target and its command line") {
    Fixture f("");
    REQUIRE(!f.res.root.name.empty());
    auto profile = resolve_profile(f.res.root, "debug");
    REQUIRE_OK(profile);
    const auto source = f.dir.path / "dep" / "src" / "dep.cpp";
    const auto commands = f.dir.path / "compile_commands.json";
    REQUIRE_OK(fs::write_file(commands, std::format("[{{\"directory\": \"/b\", \"file\": \"{}\", \"arguments\": "
                                                    "[\"c++\", \"-DX\", \"-c\", \"dep.cpp\"]}}]",
                                                    source.generic_string())));
    auto answer = why_settings::explain_source(f.context(*profile), source, commands);
    REQUIRE_OK(answer);
    CHECK_EQ(answer->target, std::string{"the library of `dep` (CMake target `cx_dep`)"});
    CHECK_EQ(answer->command, std::string{"c++ -DX -c dep.cpp"});
    // Only what reaches `dep`: its private define, not the root's features.
    CHECK(std::ranges::any_of(answer->settings, [](const auto& e) { return e.subject == "DEP_INTERNAL"; }));
    CHECK(std::ranges::none_of(answer->settings, [](const auto& e) { return e.subject == "CX_FEATURE_APP_TLS=1"; }));
    CHECK_ERR(why_settings::explain_source(f.context(*profile), f.dir.path / "other.cpp", std::nullopt));
}

TEST_CASE("why settings: the compiler from each layer") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "cx.toml", "[package]\nname = \"p\"\n\n[toolchain]\n"
                                                    "min-version = \"14\"\ncxx = \"manifest-c++\"\n"));
    REQUIRE_OK(
        fs::write_file(dir.path / ".cx" / "config.toml", "# project settings\n[toolchain]\ncxx = \"config-c++\"\n"));
    auto m = load_manifest(dir.path);
    REQUIRE_OK(m);
    auto table = toml::parse_file(dir.path / ".cx" / "config.toml");
    REQUIRE_OK(table);
    auto config = config::merge(
        {{.origin = "project config", .table = *table, .base = dir.path, .file = dir.path / ".cx" / "config.toml"}});
    REQUIRE_OK(config);
    Toolchain toolchain;
    toolchain.cxx = "/nowhere/config-c++";
    toolchain.cxx_key = "toolchain.cxx";
    toolchain.cc = "/nowhere/cc";
    toolchain.cc_key = "toolchain.cc";
    // The configuration file wins over cx.toml, field by field.
    const auto from_config = why_settings::explain_toolchain(*m, *config, toolchain);
    REQUIRE(from_config.size() == 2);
    CHECK_EQ(text({from_config.front()}),
             std::string{"C++ compiler: /nowhere/config-c++\n"
                         "  chosen by toolchain.cxx = \"config-c++\"  (.cx/config.toml:3)\n"
                         "    overrides toolchain.cxx = \"manifest-c++\"  (cx.toml:6)\n"});
    // CXX wins over both.
    Env cxx{"CXX", "env-c++"};
    toolchain.cxx = "/nowhere/env-c++";
    toolchain.cxx_key = "CXX";
    const auto from_env = why_settings::explain_toolchain(*m, *config, toolchain);
    CHECK(text({from_env.front()})
              .starts_with("C++ compiler: /nowhere/env-c++\n"
                           "  chosen by CXX=env-c++  (environment)\n"
                           "    overrides toolchain.cxx = \"config-c++\"  (.cx/config.toml:3)\n"
                           "    overrides toolchain.cxx = \"manifest-c++\"  (cx.toml:6)\n"));
    // Only cx.toml.
    toolchain.cxx = "/nowhere/manifest-c++";
    toolchain.cxx_key = "toolchain.cxx";
    const auto from_manifest = why_settings::explain_toolchain(*m, config::Config{}, toolchain);
    CHECK(text({from_manifest.front()}).contains("  chosen by toolchain.cxx = \"manifest-c++\"  (cx.toml:6)\n"));
}

TEST_CASE("why settings: what a query matches") {
    CHECK(why_settings::matches("NDEBUG", "NDEBUG", true));
    CHECK(why_settings::matches("CI=1", "CI", true));
    CHECK(!why_settings::matches("CI_BUILD=1", "CI", true));
    CHECK(!why_settings::matches("CI=1", "CI=2", true));
    CHECK(why_settings::matches("-fsanitize=address,undefined", "-fsanitize=address", false));
    CHECK(why_settings::matches("-fsanitize=address,undefined", "-fsanitize=undefined,address", false));
    CHECK(!why_settings::matches("-fsanitize=address", "-fsanitize=thread", false));
    CHECK(why_settings::matches("-O2", "-O", false));
    CHECK(!why_settings::matches("-O2", "-O3", false));
}

TEST_CASE("toml: values remember the line of their key") {
    auto doc = toml::parse("# comment\n[package]\nname = \"x\"\n\n[[bin]]\nname = \"a\"\n[[bin]]\nname = \"b\"\n"
                           "[profile.ci]\ndefines = [\n  \"A\",\n]\ninherits = \"debug\"\n");
    REQUIRE_OK(doc);
    const auto line = [&](std::initializer_list<std::string_view> keys) {
        const auto* value = toml::find_path(*doc, keys);
        return value != nullptr ? value->line() : std::size_t{0};
    };
    CHECK_EQ(line({"package"}), std::size_t{2});
    CHECK_EQ(line({"package", "name"}), std::size_t{3});
    CHECK_EQ(line({"bin", "name"}), std::size_t{8}); // the last [[bin]]
    CHECK_EQ(line({"profile", "ci", "defines"}), std::size_t{10});
    CHECK_EQ(line({"profile", "ci", "inherits"}), std::size_t{13});
    CHECK(toml::find_path(*doc, {"profile", "release"}) == nullptr);
}

TEST_CASE("why settings: c-flags and cxx-flags, the package's and the profile's") {
    Fixture f("\n[build]\ncxx-flags = [\"-fno-rtti\"]\n\n[profile.debug]\nc-flags = [\"-fcommon\"]\n");
    REQUIRE(!f.res.root.name.empty());
    auto profile = resolve_profile(f.res.root, "debug");
    REQUIRE_OK(profile);
    const auto context = f.context(*profile);
    const auto cxx = text(matching(why_settings::all_flags(context), "-fno-rtti", false));
    CHECK(cxx.contains("cxx-flags = [\"-fno-rtti\"]"));
    CHECK(cxx.contains("(cx.toml:13)"));
    const auto c = text(matching(why_settings::all_flags(context), "-fcommon", false));
    CHECK(c.contains("[profile.debug] c-flags = [\"-fcommon\"]"));
}

TEST_CASE("why settings: --source lists only what reaches the file's language and package") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "cx.toml", "[package]\nname = \"app\"\nstandard = 17\n\n[dependencies]\n"
                                                    "mixed = { path = \"mixed\" }\n"));
    REQUIRE_OK(fs::write_file(dir.path / "src" / "main.cpp", "int main() {}\n"));
    REQUIRE_OK(fs::write_file(dir.path / "mixed" / "cx.toml",
                              "[package]\nname = \"mixed\"\nstandard = 23\ninterface-standard = 20\n"
                              "c-standard = 11\n\n[build]\nc-flags = [\"-fcommon\"]\ncxx-flags = [\"-fno-rtti\"]\n"));
    REQUIRE_OK(fs::write_file(dir.path / "mixed" / "src" / "a.c", "int a;\n"));
    REQUIRE_OK(fs::write_file(dir.path / "mixed" / "src" / "b.cpp", "int b;\n"));
    auto app = load_manifest(dir.path);
    auto mixed = load_manifest(dir.path / "mixed");
    REQUIRE_OK(app);
    REQUIRE_OK(mixed);
    Resolution res;
    res.root = *app;
    res.root_dependencies = {"mixed"};
    ResolvedPackage package;
    package.name = "mixed";
    package.declaration = res.root.dependencies.front();
    package.manifest = *mixed;
    res.packages.push_back(std::move(package));
    std::map<std::string, PackageLayout> layouts;
    layouts["app"].library_sources = {dir.path / "src" / "main.cpp"};
    layouts["mixed"].library_sources = {dir.path / "mixed" / "src" / "a.c", dir.path / "mixed" / "src" / "b.cpp"};
    auto profile = resolve_profile(res.root, "debug");
    REQUIRE_OK(profile);
    const why_settings::Context context{
        .resolution = res, .layouts = layouts, .profile = *profile, .compilers = {lints::Compiler::Gcc}};
    const auto subjects = [&](const std::filesystem::path& file) {
        std::set<std::string> out;
        if (auto answer = why_settings::explain_source(context, dir.path / file, std::nullopt)) {
            for (const auto& e : answer->settings) {
                out.insert(e.subject);
            }
        }
        return out;
    };
    const auto c = subjects("mixed/src/a.c");
    CHECK(c.contains("-std=gnu11") && c.contains("-fcommon"));
    CHECK(!c.contains("-std=c++23") && !c.contains("-std=c++20") && !c.contains("-fno-rtti"));
    const auto cxx = subjects("mixed/src/b.cpp");
    CHECK(cxx.contains("-std=c++23") && cxx.contains("-fno-rtti"));
    CHECK(!cxx.contains("-std=c++20") && !cxx.contains("-std=gnu11") && !cxx.contains("-fcommon"));
    const auto user = subjects("src/main.cpp");
    CHECK(user.contains("-std=c++17") && user.contains("-std=c++20") && !user.contains("-std=c++23"));
}
