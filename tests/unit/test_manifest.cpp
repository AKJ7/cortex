/**
 * @file test_manifest.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for parsing and validating `cx.toml`.
 */
#include "test.hpp"

#include "cx/project/manifest.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstdint>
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
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Result<Manifest> load(const TempDir& dir, std::string_view text) {
    return fs::write_file(dir.path / "cx.toml", text).and_then([&] { return load_manifest(dir.path); });
}

} // namespace

TEST_CASE("manifest: full example") {
    TempDir dir;
    (void)fs::create_directories(dir.path.parent_path() / "sibling");
    const auto m = load(dir, R"(
[package]
name = "demo-app"
version = "1.2.3"
language = "c++"
standard = "c++20"
authors = ["someone"]

[dependencies]
fmt = { git = "https://github.com/fmtlib/fmt", tag = "11.0.0", targets = ["fmt::fmt"] }
zlib = { system = "ZLIB", version = "1.2" }
local = { path = "../sibling" }

[dev-dependencies]
checker = { path = "../sibling", options = ["X=1"] }

[build]
defines = ["FOO=1"]
warnings = false
)");
    REQUIRE_OK(m);
    CHECK_EQ(m->name, "demo-app");
    CHECK_EQ(m->version, "1.2.3");
    CHECK(m->language == Language::Cxx);
    CHECK_EQ(m->standard, 20);
    CHECK_EQ(m->dev_dependencies.size(), 1u);
    CHECK(m->build.defines == std::vector<std::string>{"FOO=1"});
    CHECK(!m->build.warnings);

    REQUIRE(m->dependencies.size() == 3u); // std::map ordering: fmt, local, zlib
    const auto& fmt = m->dependencies[0];
    CHECK(fmt.kind == Dependency::Kind::Git);
    CHECK_EQ(fmt.git.source_id(), "git+https://github.com/fmtlib/fmt?tag=11.0.0");
    CHECK_EQ(fmt.git.ref(), "refs/tags/11.0.0");
    CHECK(fmt.targets == std::vector<std::string>{"fmt::fmt"});

    const auto& local = m->dependencies[1];
    CHECK(local.kind == Dependency::Kind::Path);
    CHECK(local.path.path.is_absolute());

    const auto& zlib = m->dependencies[2];
    CHECK(zlib.kind == Dependency::Kind::System);
    CHECK_EQ(zlib.system.package, "ZLIB");
    CHECK_EQ(zlib.system.version.value_or(""), "1.2");
}

TEST_CASE("manifest: defaults") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"x\"\n");
    REQUIRE_OK(m);
    CHECK_EQ(m->version, "0.1.0");
    CHECK_EQ(m->standard, 23);
    const auto c = load(dir, "[package]\nname = \"x\"\nlanguage = \"c\"\n");
    REQUIRE_OK(c);
    CHECK_EQ(c->standard, 17);
}

TEST_CASE("manifest: invalid") {
    TempDir dir;
    CHECK_ERR(load(dir, "[package]\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"1bad\"\n"));
    CHECK_ERR(load(dir, "[package]\nname = 3\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\nstandard = 21\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = \"not a version\"\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = {}\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { git = \"x\", version = \"^1\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { git = \"x\", registry = \"r\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\nversion = \"1.0\"\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { git = \"x\", path = \"y\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { git = \"x\", tag = \"a\", rev = \"b\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { path = \"y\", tag = \"a\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { git = 1 }\n"));
}

TEST_CASE("manifest: registry dependencies") {
    TempDir dir;
    const auto m = load(dir, R"(
[package]
name = "x"

[dependencies]
fmt = "11.1"
spdlog = { version = "^1.14", registry = "internal", targets = ["spdlog::spdlog"] }
fork = { git = "https://example.invalid/fork", version = "2.0.1" }
)");
    REQUIRE_OK(m);
    REQUIRE(m->dependencies.size() == 3u); // fmt, fork, spdlog
    const auto& fmt = m->dependencies[0];
    CHECK(fmt.kind == Dependency::Kind::Registry);
    CHECK_EQ(fmt.registry.requirement, "11.1");
    CHECK(fmt.registry.versions.contains(Version{11, 9, 0, {}, {}}));
    CHECK(!fmt.registry.versions.contains(Version{12, 0, 0, {}, {}}));
    CHECK(!fmt.registry.registry.has_value());

    const auto& fork = m->dependencies[1];
    CHECK(fork.kind == Dependency::Kind::Git);
    CHECK(fork.provided_version == Version{2, 0, 1, {}, {}});

    const auto& spdlog = m->dependencies[2];
    CHECK(spdlog.kind == Dependency::Kind::Registry);
    CHECK_EQ(spdlog.registry.registry.value_or(""), "internal");
    CHECK(spdlog.targets == std::vector<std::string>{"spdlog::spdlog"});
}

TEST_CASE("manifest: errors name the file") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"x\"\nlanguage = \"rust\"\n");
    REQUIRE(!m);
    CHECK(m.error().message().starts_with("failed to parse `"));
    CHECK(m.error().message().find("rust") != std::string::npos);
}

TEST_CASE("manifest: names") {
    CHECK(is_valid_package_name("my-lib_2"));
    CHECK(!is_valid_package_name("-x"));
    CHECK(!is_valid_package_name("a b"));
    CHECK_EQ(to_identifier("my-lib"), "my_lib");
}

TEST_CASE("lockfile: version 1 files still load") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "cx.lock", R"(version = 1

[[package]]
name = "greeter"
source = "git+file:///x?tag=v1"
commit = "abc123"
)"));
    const auto lock = load_lockfile(dir.path / "cx.lock");
    REQUIRE_OK(lock);
    REQUIRE(lock->packages.size() == 1u);
    CHECK_EQ(lock->packages[0].commit.value_or(""), "abc123");
    CHECK(lock->packages[0].version.empty());

    REQUIRE_OK(fs::write_file(dir.path / "cx.lock", "version = 2\n[[package]]\nname = \"a\"\nsource = \"x\"\n"));
    CHECK_ERR(load_lockfile(dir.path / "cx.lock")); // v2 entries need a version
}

TEST_CASE("manifest: features and optional dependencies") {
    TempDir dir;
    const auto m = load(dir, R"(
[package]
name = "x"

[dependencies]
fmt = { version = "^11", features = ["color"], default-features = false }
json = { version = "^3", optional = true }

[features]
default = ["std"]
std = []
serde = ["dep:json", "fmt/os"]
)");
    REQUIRE_OK(m);
    REQUIRE(m->dependencies.size() == 2u);
    const auto& fmt = m->dependencies[0];
    CHECK(fmt.features == std::vector<std::string>{"color"});
    CHECK(!fmt.default_features);
    CHECK(!fmt.optional);
    CHECK(m->dependencies[1].optional);
    CHECK(m->features.size() == 3u);
    const auto serde = m->features.find("serde");
    REQUIRE(serde != m->features.end());
    CHECK(serde->second == std::vector<std::string>{"dep:json", "fmt/os"});
}

TEST_CASE("manifest: invalid features") {
    TempDir dir;
    const std::string head = "[package]\nname = \"x\"\n[dependencies]\nfmt = \"1\"\njson = { version = \"1\", optional = true }\n";
    CHECK_ERR(load(dir, head + "[features]\na = [\"dep:fmt\"]\n"));    // fmt is not optional
    CHECK_ERR(load(dir, head + "[features]\na = [\"missing/x\"]\n"));  // not a dependency
    CHECK_ERR(load(dir, head + "[features]\na = [\"nothing\"]\n"));    // neither feature nor optional dep
    CHECK_ERR(load(dir, head + "[features]\njson = []\n"));            // clashes with the optional dependency
    CHECK_ERR(load(dir, head + "[features]\n\"-bad\" = []\n"));        // invalid name
    CHECK_ERR(load(dir, head + "[features]\na = \"std\"\n"));          // not an array
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dev-dependencies]\nt = { version = \"1\", optional = true }\n"));
    CHECK_OK(load(dir, head + "[features]\na = [\"json\", \"b\"]\nb = [\"fmt/x\"]\n"));
}

TEST_CASE("manifest: weak and CMake-option feature items") {
    TempDir dir;
    (void)fs::create_directories(dir.path.parent_path() / "sibling");
    const auto m = load(dir, R"([package]
name = "x"

[dependencies]
fmt = { version = "^11", optional = true }
plain = { path = "../sibling" }

[features]
serde = ["fmt?/serde"]
fast = ["plain/FAST_MODE=ON", "plain?/LEVEL=3"]
)");
    REQUIRE_OK(m);
    const auto serde = m->features.find("serde");
    REQUIRE(serde != m->features.end());
    CHECK(serde->second == std::vector<std::string>{"fmt?/serde"});
    const auto bad = [&](std::string_view item) {
        return load(dir, std::format("[package]\nname = \"x\"\n[dependencies]\nfmt = \"1\"\n[features]\nf = [\"{}\"]\n",
                                     item));
    };
    CHECK_ERR(bad("nope?/x"));     // not a dependency
    CHECK_ERR(bad("fmt?/"));       // no feature
    CHECK_ERR(bad("fmt/=ON"));     // no variable name
    CHECK_ERR(bad("fmt/A B=1"));   // not a variable name
    CHECK_ERR(bad("fmt/bad name")); // not a feature name
    CHECK_OK(bad("fmt/KEY=with spaces"));
}

TEST_CASE("manifest: generators") {
    TempDir dir;
    const auto m = load(dir, R"([package]
name = "x"

[[generate]]
command = ["protoc", "--cpp_out={out}", "proto/api.proto"]
inputs = ["proto/*.proto"]
outputs = ["api.pb.h", "api.pb.cc"]
)");
    REQUIRE_OK(m);
    REQUIRE(m->generators.size() == 1u);
    CHECK(m->generators[0].command.front() == "protoc");
    CHECK_EQ(m->generators[0].outputs.size(), 2u);
    CHECK(m->has_build_scripts());
    const auto bad = [&](std::string_view generate) {
        return load(dir, std::format("[package]\nname = \"x\"\n[[generate]]\n{}", generate));
    };
    CHECK_ERR(bad("outputs = [\"a.h\"]\n"));                           // no command
    CHECK_ERR(bad("command = [\"gen\"]\n"));                           // no outputs
    CHECK_ERR(bad("command = [\"gen\"]\noutputs = [\"../escape.h\"]\n"));
    CHECK_ERR(bad("command = [\"gen\"]\noutputs = [\"/abs.h\"]\n"));
    CHECK_ERR(load(dir, "[workspace]\n[[generate]]\ncommand = [\"x\"]\noutputs = [\"y\"]\n"));
}

TEST_CASE("manifest: public dependencies") {
    TempDir dir;
    const auto m = load(dir, R"([package]
name = "p"

[dependencies]
fmt = { version = "^11", public = true }
zlib = { system = true, public = false }
spdlog = "^1"
)");
    REQUIRE_OK(m);
    REQUIRE(m->dependencies.size() == 3);
    const auto find = [&](std::string_view name) {
        return *std::ranges::find(m->dependencies, name, &Dependency::name);
    };
    CHECK_EQ(find("fmt").is_public, std::optional<bool>{true});
    CHECK_EQ(find("zlib").is_public, std::optional<bool>{false});
    CHECK(!find("spdlog").is_public);

    TempDir dev;
    const auto dev_public = load(dev, "[package]\nname = \"p\"\n[dev-dependencies]\nfmt = { version = \"1\", public = true }\n");
    REQUIRE(!dev_public);
    CHECK(dev_public.error().message().find("dev-dependency `fmt` sets `public`") != std::string::npos);
}

TEST_CASE("manifest: platform-specific dependencies") {
    TempDir dir;
    const auto m = load(dir, R"([package]
name = "p"

[dependencies]
fmt = "^11"

[target.'cfg(windows)'.dependencies]
wil = { version = "^1", optional = true }

[target.'cfg(unix)'.dev-dependencies]
unixtest = "^2"

[target.aarch64-linux-gnu.dependencies]
neon = "^1"

[target.aarch64-linux-gnu]
cc = "aarch64-linux-gnu-gcc"

[target.riscv64-linux-gnu.dependencies]
rv = "^1"

[features]
win = ["dep:wil"]
)");
    REQUIRE_OK(m);
    const auto find = [&](const std::vector<Dependency>& deps, std::string_view name) -> const Dependency* {
        auto it = std::ranges::find(deps, name, &Dependency::name);
        return it == deps.end() ? nullptr : &*it;
    };
    REQUIRE(find(m->dependencies, "wil") != nullptr);
    CHECK_EQ(find(m->dependencies, "wil")->platform, std::optional<std::string>{"cfg(windows)"});
    CHECK(find(m->dependencies, "wil")->optional);
    CHECK(!find(m->dependencies, "fmt")->platform);
    REQUIRE(find(m->dev_dependencies, "unixtest") != nullptr);
    CHECK_EQ(find(m->dev_dependencies, "unixtest")->platform, std::optional<std::string>{"cfg(unix)"});
    CHECK_EQ(find(m->dependencies, "neon")->platform, std::optional<std::string>{"aarch64-linux-gnu"});
    // A triple with toolchain settings is a platform; one with only dependencies isn't.
    CHECK(m->platforms.contains("aarch64-linux-gnu"));
    CHECK(!m->platforms.contains("riscv64-linux-gnu"));
    CHECK(!m->platforms.contains("cfg(windows)"));
    CHECK_EQ(dependency_section(*find(m->dependencies, "wil"), false), "target.\"cfg(windows)\".dependencies");
    CHECK_EQ(dependency_section(*find(m->dependencies, "fmt"), false), "dependencies");
    CHECK_EQ(dependency_section(*find(m->dev_dependencies, "unixtest"), true), "target.\"cfg(unix)\".dev-dependencies");
}

TEST_CASE("manifest: platform-specific dependency errors") {
    const auto error_of = [](std::string_view text) {
        TempDir dir;
        auto m = load(dir, text);
        return m ? std::string{} : m.error().message();
    };
    CHECK(error_of("[package]\nname = \"p\"\n[dependencies]\nfmt = \"1\"\n[target.'cfg(unix)'.dependencies]\nfmt = "
                   "\"1\"\n")
              .find("`fmt` is declared more than once") != std::string::npos);
    CHECK(error_of("[package]\nname = \"p\"\n[target.'cfg(linux)'.dependencies]\nx = \"1\"\n")
              .find("unknown condition `linux`") != std::string::npos);
    CHECK(error_of("[package]\nname = \"p\"\n[target.'cfg(unix)']\ncc = \"gcc\"\n").empty()); // a warning only
    CHECK(error_of("[workspace]\nmembers = []\n[target.'cfg(unix)'.dependencies]\nx = \"1\"\n")
              .find("virtual workspace") != std::string::npos);
}

TEST_CASE("manifest: [resolver]") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"p\"\nstandard = 17\n[resolver]\nincompatible-standards = \"deny\"\n"
                             "max-standard = \"c++20\"\n");
    REQUIRE_OK(m);
    CHECK(m->resolver.incompatible_standards == ResolverSpec::Standards::Deny);
    CHECK_EQ(m->resolver.max_standard, std::optional<int>{20});
    TempDir bad;
    CHECK_ERR(load(bad, "[package]\nname = \"p\"\n[resolver]\nincompatible-standards = \"maybe\"\n"));
    CHECK(standard_year(Language::Cxx, 98) < standard_year(Language::Cxx, 11));
    CHECK(standard_year(Language::C, 99) < standard_year(Language::C, 11));
    CHECK(standard_year(Language::Cxx, 23) < standard_year(Language::Cxx, 26));
}

TEST_CASE("manifest: [test] timeout") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"p\"\n[test]\ntimeout = 120\n");
    REQUIRE_OK(m);
    CHECK_EQ(m->test.timeout, std::optional<std::int64_t>{120});
    TempDir none;
    const auto plain = load(none, "[package]\nname = \"p\"\n");
    REQUIRE_OK(plain);
    CHECK(!plain->test.timeout.has_value());
    TempDir zero;
    CHECK_ERR(load(zero, "[package]\nname = \"p\"\n[test]\ntimeout = 0\n"));
    TempDir text;
    CHECK_ERR(load(text, "[package]\nname = \"p\"\n[test]\ntimeout = \"1m\"\n"));
}

TEST_CASE("manifest: build-dependencies and {bin:...}") {
    TempDir dir;
    (void)fs::create_directories(dir.path.parent_path() / "gen");
    const auto m = load(dir, R"([package]
name = "p"

[build-dependencies]
gen = { path = "../gen" }

[[generate]]
command = ["{bin:gen/gen}", "--out", "{out}/x.hpp", "--with={bin:gen/helper}"]
outputs = ["x.hpp"]
)");
    REQUIRE_OK(m);
    REQUIRE(m->build_dependencies.size() == 1u);
    CHECK_EQ(m->build_dependencies[0].name, "gen");
    CHECK_EQ(bin_placeholders("--with={bin:gen/helper} {bin:a/b}"),
             (std::vector<std::pair<std::string, std::string>>{{"gen", "helper"}, {"a", "b"}}));
    const auto error_of = [](std::string_view text) {
        TempDir d;
        auto r = load(d, text);
        return r ? std::string{} : r.error().message();
    };
    CHECK(error_of("[package]\nname = \"p\"\n[[generate]]\ncommand = [\"{bin:gen/gen}\"]\noutputs = [\"x\"]\n")
              .find("`gen` is not in [build-dependencies]") != std::string::npos);
    CHECK(error_of("[package]\nname = \"p\"\n[[generate]]\ncommand = [\"{bin:gen}\"]\noutputs = [\"x\"]\n")
              .find("write `{bin:<package>/<binary>}`") != std::string::npos);
    CHECK(error_of("[package]\nname = \"p\"\n[build-dependencies]\ngen = { version = \"1\", optional = true }\n")
              .find("can't be optional") != std::string::npos);
    CHECK(error_of("[package]\nname = \"p\"\n[dependencies]\ngen = \"1\"\n[build-dependencies]\ngen = \"1\"\n")
              .find("declared once") != std::string::npos);
}

TEST_CASE("manifest: vcpkg dependencies") {
    TempDir dir;
    const auto m = load(dir, R"(
[package]
name = "x"

[dependencies]
fmt = { vcpkg = true, features = ["color"], default-features = false }
zlib = { vcpkg = "zlib", package = "ZLIB", version = "1.3", components = ["a"] }
)");
    REQUIRE_OK(m);
    REQUIRE(m->dependencies.size() == 2U);
    const auto& fmt = m->dependencies[0];
    CHECK(fmt.kind == Dependency::Kind::Vcpkg);
    CHECK(fmt.is_external());
    CHECK_EQ(fmt.vcpkg.port, "fmt");
    CHECK_EQ(fmt.system.package, "fmt"); // find_package() name
    CHECK_EQ(fmt.features.size(), 1U);
    CHECK(!fmt.default_features);
    const auto& zlib = m->dependencies[1];
    CHECK_EQ(zlib.vcpkg.port, "zlib");
    CHECK_EQ(zlib.system.package, "ZLIB");
    CHECK_EQ(zlib.system.version.value_or(""), "1.3");
    CHECK_EQ(zlib.system.components.size(), 1U);

    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { vcpkg = false }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { vcpkg = \"Not_A_Port\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { vcpkg = true, path = \"y\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { vcpkg = true, registry = \"r\" }\n"));
    // A vcpkg port's features go in its declaration, not in `dep/feature`.
    const auto weak = load(dir, "[package]\nname = \"x\"\n[dependencies]\nfmt = { vcpkg = true }\n"
                                "[features]\nfancy = [\"fmt/color\"]\n");
    REQUIRE(!weak);
    CHECK(weak.error().message().find("vcpkg port's features") != std::string::npos);
    const auto build = load(dir, "[package]\nname = \"x\"\n[build-dependencies]\nfmt = { vcpkg = true }\n");
    CHECK_ERR(build);
}

TEST_CASE("manifest: build-system, libs and include-dirs") {
    TempDir dir;
    const auto m = load(dir, R"(
[package]
name = "x"

[dependencies]
zlib = { path = "../zlib", build-system = "configure", libs = ["z"], options = ["--static"] }
shout = { git = "file:///shout", build-system = "scons", libs = ["build/shout"], include-dirs = ["include"] }
plain = { path = "../plain" }
)");
    REQUIRE_OK(m);
    REQUIRE(m->dependencies.size() == 3U);
    const auto find = [&](std::string_view name) {
        return *std::ranges::find(m->dependencies, name, &Dependency::name);
    };
    CHECK(find("zlib").build_system == BuildSystem::Configure);
    CHECK_EQ(find("zlib").libs.size(), 1U);
    CHECK(find("shout").build_system == BuildSystem::SCons);
    CHECK_EQ(find("shout").include_dirs.size(), 1U);
    CHECK(find("plain").build_system == BuildSystem::Auto);

    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nz = { path = \"y\", build-system = \"bazel\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nz = { version = \"1\", build-system = \"cmake\" }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nz = { system = true, libs = [\"z\"] }\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\nz = { path = \"y\", components = [\"a\"] }\n"));
    // configure and SCons projects have options, not features.
    CHECK_ERR(load(dir, "[package]\nname = \"x\"\n[dependencies]\n"
                        "z = { path = \"y\", build-system = \"scons\", features = [\"a\"] }\n"));
}

TEST_CASE("manifest: authors as in uv, and as strings") {
    TempDir dir;
    const auto m = load(dir, R"(
[package]
name = "x"
authors = [
    { name = "Ada Lovelace", email = "ada@example.com" },
    { name = "Charles Babbage" },
    { email = "team@example.com" },
    "Grace Hopper <grace@example.com>",
]
)");
    REQUIRE_OK(m);
    REQUIRE(m->authors.size() == 4U);
    CHECK(m->authors[0] == Author{.name = "Ada Lovelace", .email = "ada@example.com"});
    CHECK(m->authors[1] == Author{.name = "Charles Babbage", .email = std::nullopt});
    CHECK(m->authors[2] == Author{.name = std::nullopt, .email = "team@example.com"});
    CHECK(m->authors[3] == Author{.name = "Grace Hopper", .email = "grace@example.com"});
    CHECK_EQ(to_string(m->authors[0]), "Ada Lovelace <ada@example.com>");
    CHECK_EQ(to_string(m->authors[2]), "<team@example.com>");
    CHECK_EQ(author_toml(m->authors[0]), R"({ name = "Ada Lovelace", email = "ada@example.com" })");
    CHECK_EQ(author_toml(m->authors[1]), R"({ name = "Charles Babbage" })");

    const auto bad = [&](std::string_view authors) {
        return load(dir, std::format("[package]\nname = \"x\"\nauthors = {}\n", authors));
    };
    CHECK_ERR(bad(R"("Ada")"));                          // not an array
    CHECK_ERR(bad(R"([{}])"));                           // neither name nor email
    CHECK_ERR(bad(R"([{ name = "Ada", email = "nope" }])"));
    CHECK_ERR(bad(R"([{ name = "A <b>" }])"));
    CHECK_ERR(bad(R"([{ name = 3 }])"));
    CHECK_ERR(bad(R"([3])"));
    CHECK_ERR(bad(R"(["Ada <ada@example.com"])"));
    const auto message = bad(R"([{ email = "a@b@c" }])");
    REQUIRE(!message);
    CHECK(message.error().message().find("package.authors[0]") != std::string::npos);
    CHECK(message.error().message().find("is not an email address") != std::string::npos);
}

TEST_CASE("manifest: parsing an author string") {
    CHECK(parse_author("Ada <ada@example.com>").value_or(Author{}) == Author{.name = "Ada", .email = "ada@example.com"});
    CHECK(parse_author("  Ada Lovelace  ").value_or(Author{}) == Author{.name = "Ada Lovelace", .email = std::nullopt});
    CHECK(parse_author("<ada@example.com>").value_or(Author{}) == Author{.name = std::nullopt, .email = "ada@example.com"});
    CHECK_ERR(parse_author(""));
    CHECK_ERR(parse_author("Ada <ada@example.com> trailing"));
    CHECK_ERR(parse_author("Ada <>"));
}

TEST_CASE("manifest: package.cx-version") {
    const auto v = parse_cx_version("1.2");
    REQUIRE_OK(v);
    CHECK_EQ(v->to_string(), "1.2.0");
    const auto patch = parse_cx_version("0.5.3");
    REQUIRE_OK(patch);
    CHECK_EQ(cx_version_text(*patch), "0.5.3");
    CHECK_EQ(cx_version_text(*v), "1.2");
    CHECK_ERR(parse_cx_version("1"));
    CHECK_ERR(parse_cx_version(">=1.2"));
    CHECK_ERR(parse_cx_version("1.2.3.4"));
    CHECK_ERR(parse_cx_version("1.x"));
    CHECK_ERR(parse_cx_version("1.2-beta"));

    CHECK_OK(check_cx_version("app", *v, Version{1, 2, 0, {}, {}}));
    CHECK_OK(check_cx_version("app", *v, Version{2, 0, 0, {}, {}}));
    const auto old = check_cx_version("app", Version{0, 5, 0, {}, {}}, Version{0, 4, 2, {}, {}});
    REQUIRE(!old);
    CHECK_EQ(old.error().message(), "`app` needs cx 0.5 or newer (this is cx 0.4.2); update cx with `cx self update`");

    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"p\"\ncx-version = \"1.0\"\n[resolver]\n"
                             "incompatible-cx-versions = \"deny\"\n");
    REQUIRE_OK(m);
    CHECK(m->cx_version == Version{1, 0, 0, {}, {}});
    CHECK(m->resolver.incompatible_cx_versions == ResolverSpec::Policy::Deny);
    CHECK_EQ(needed_cx_version(*m).second, "package.cx-version"); // the first key of the newest version

    // A newer cx's manifest stops before its unknown keys and sections are read.
    TempDir newer;
    const auto future = load(newer, "[package]\nname = \"app\"\ncx-version = \"99.0\"\nfuture-key = 1\n[future]\n");
    REQUIRE(!future);
    CHECK(future.error().message().find("`app` needs cx 99.0 or newer") != std::string::npos);
    TempDir bad;
    CHECK_ERR(load(bad, "[package]\nname = \"p\"\ncx-version = \"^1\"\n"));
}

TEST_CASE("manifest: the cx version a manifest needs") {
    TempDir dir;
    const auto plain = load(dir, "[package]\nname = \"p\"\n");
    REQUIRE_OK(plain);
    CHECK_EQ(needed_cx_version(*plain).first.to_string(), "1.0.0");
    CHECK_EQ(needed_cx_version(*plain).second, "");
    TempDir timed;
    const auto t = load(timed, "[package]\nname = \"p\"\n[test]\ntimeout = 5\n");
    REQUIRE_OK(t);
    CHECK_EQ(needed_cx_version(*t).first.to_string(), "1.1.0");
    CHECK_EQ(needed_cx_version(*t).second, "test.timeout");
}

TEST_CASE("manifest: [test] framework and [test.programs]") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"p\"\n[test]\nframework = \"gtest\"\n"
                             "[test.programs.unit]\nframework = \"cx\"\n");
    REQUIRE_OK(m);
    CHECK_EQ(m->test.framework, std::optional<std::string>{"gtest"});
    REQUIRE(m->tests.size() == 1);
    CHECK_EQ(m->tests[0].name, "unit");
    CHECK_EQ(m->tests[0].harness, std::optional<std::string>{"cx"});
    CHECK_EQ(needed_cx_version(*m).first.to_string(), "1.3.0");
    TempDir unknown;
    CHECK_ERR(load(unknown, "[package]\nname = \"p\"\n[test]\nframework = \"boost\"\n"));
    TempDir missing;
    CHECK_ERR(load(missing, "[package]\nname = \"p\"\n[test.programs.unit]\ntimeout = 3\n"));
    TempDir flat;
    CHECK_ERR(load(flat, "[package]\nname = \"p\"\n[test]\nprograms = { unit = \"cx\" }\n"));
    TempDir virt;
    CHECK_ERR(load(virt, "[workspace]\nmembers = []\n[test]\nframework = \"cx\"\n"));
}

TEST_CASE("manifest: [[bench]] harness") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"p\"\n[[bench]]\nname = \"parse\"\nharness = \"nanobench\"\n");
    REQUIRE_OK(m);
    REQUIRE(m->benches.size() == 1);
    CHECK_EQ(m->benches[0].harness, std::optional<std::string>{"nanobench"});
    CHECK_EQ(needed_cx_version(*m).second, "bench.harness");
    TempDir unknown;
    CHECK_ERR(load(unknown, "[package]\nname = \"p\"\n[[bench]]\nname = \"parse\"\nharness = \"criterion\"\n"));
    TempDir bin;
    CHECK_ERR(load(bin, "[package]\nname = \"p\"\n[[bin]]\nname = \"tool\"\nharness = \"catch2\"\n"));
}

TEST_CASE("manifest: package and workspace metadata are never warned about") {
    TempDir dir;
    const auto before = term::warning_count();
    const auto m = load(dir, R"(
[package]
name = "meta"

[package.metadata.cx-bloat]
ignore = ["third_party/*"]
deep = { nested = { anything = [1, 2.5, true, { x = "y" }] } }

[package.metadata.docs]
logo = "docs/logo.png"

[workspace]
members = []

[workspace.metadata.release]
tag-prefix = "v"
)");
    REQUIRE_OK(m);
    CHECK_EQ(term::warning_count(), before);
    REQUIRE(m->metadata.has_value());
    CHECK(m->metadata->contains("cx-bloat"));
    CHECK(m->metadata->contains("docs"));
    REQUIRE(m->workspace.has_value());
    REQUIRE(m->workspace->metadata.has_value());
    CHECK(m->workspace->metadata->contains("release"));
    CHECK_EQ(needed_cx_version(*m).second, std::string{"package.metadata"});
}

TEST_CASE("manifest: metadata.cx is checked") {
    TempDir dir;
    const auto m = load(dir, R"(
[package]
name = "meta"

[dependencies]
spdlog = "1"
fmt = { version = "11", optional = true }

[features]
json = []

[package.metadata.cx]
used-dependencies = ["spdlog"]
skip-feature-sets = [["json", "fmt"], []]
semver-check-exclude = ["include/meta/testing.hpp"]
)");
    REQUIRE_OK(m);
    CHECK_EQ(m->metadata_cx.used_dependencies, std::vector<std::string>{"spdlog"});
    REQUIRE(m->metadata_cx.skip_feature_sets.size() == 2);
    CHECK_EQ(m->metadata_cx.skip_feature_sets[0], (std::vector<std::string>{"fmt", "json"}));
    CHECK(m->metadata_cx.skip_feature_sets[1].empty());
    CHECK_EQ(m->metadata_cx.semver_check_exclude, std::vector<std::string>{"include/meta/testing.hpp"});

    CHECK_ERR(load(dir, "[package]\nname = \"meta\"\n[package.metadata.cx]\nused-dependencies = [\"nope\"]\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"meta\"\n[package.metadata.cx]\nskip-feature-sets = [[\"nope\"]]\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"meta\"\n[package.metadata.cx]\nskip-feature-sets = [\"json\"]\n"));
    // Only the headers in `include/` are checked, so nothing else can be left out.
    CHECK_ERR(
        load(dir, "[package]\nname = \"meta\"\n[package.metadata.cx]\nsemver-check-exclude = [\"testing.hpp\"]\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"meta\"\n[package.metadata]\ncx = 1\n"));
    // Unknown keys under metadata.cx are cx's own, so they warn.
    const auto before = term::warning_count();
    CHECK_OK(load(dir, "[package]\nname = \"meta\"\n[package.metadata.cx]\nnot-a-key = 1\n"));
    CHECK_EQ(term::warning_count(), before + 1);
}

TEST_CASE("manifest: build = \"cmake\"") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"bigapp\"\nbuild = \"cmake\"\n[dependencies]\nfmt = \"11\"\n");
    REQUIRE_OK(m);
    CHECK(m->cmake_build);
    CHECK_EQ(needed_cx_version(*m).second, std::string{"package.build"});
    CHECK(!load(dir, "[package]\nname = \"bigapp\"\nbuild = \"cx\"\n")->cmake_build);
    CHECK_ERR(load(dir, "[package]\nname = \"bigapp\"\nbuild = \"make\"\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"bigapp\"\nbuild = \"cmake\"\n[lib]\nkind = \"shared\"\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"bigapp\"\nbuild = \"cmake\"\n[[bin]]\nname = \"x\"\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"bigapp\"\nbuild = \"cmake\"\n[build]\ndefines = [\"X\"]\n"));
}

TEST_CASE("manifest: [resolver.constraints] and [resolver.overrides]") {
    TempDir dir;
    const auto m = load(dir, R"([package]
name = "app"

[resolver.constraints]
zlib = ">=1.3.1"

[resolver.overrides]
spdlog = "^2"
)");
    REQUIRE_OK(m);
    REQUIRE(m->resolver.constraints.size() == 1);
    const auto zlib = m->resolver.constraints.find("zlib");
    REQUIRE(zlib != m->resolver.constraints.end());
    CHECK_EQ(zlib->second.requirement, ">=1.3.1");
    CHECK(zlib->second.versions.contains(*Version::parse("1.3.1")));
    CHECK(!zlib->second.versions.contains(*Version::parse("1.3.0")));
    const auto spdlog = m->resolver.overrides.find("spdlog");
    REQUIRE(spdlog != m->resolver.overrides.end());
    CHECK(spdlog->second.versions.contains(*Version::parse("2.1.0")));
    CHECK_EQ(needed_cx_version(*m).second, "resolver.constraints");

    CHECK_ERR(load(dir, "[package]\nname = \"app\"\n\n[resolver.constraints]\nzlib = \"not a version\"\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"app\"\n\n[resolver.overrides]\nspdlog = 2\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"app\"\n\n[resolver.constraints]\n\"bad name\" = \"^1\"\n"));
}

TEST_CASE("manifest: [[resource]]") {
    TempDir dir;
    const auto m = load(dir, R"([package]
name = "game"

[[resource]]
files = ["assets/**"]
to = "assets"

[[resource]]
files = ["config/default.toml"]
targets = ["bin:editor", "test:smoke"]
)");
    REQUIRE_OK(m);
    REQUIRE(m->resources.size() == 2);
    CHECK_EQ(m->resources[0].files, std::vector<std::string>{"assets/**"});
    CHECK_EQ(m->resources[0].to, std::string{"assets"});
    CHECK(m->resources[0].targets.empty());
    CHECK_EQ(m->resources[1].to, std::string{"."}); // next to the program
    CHECK_EQ(m->resources[1].targets, (std::vector<std::string>{"bin:editor", "test:smoke"}));
    CHECK_EQ(needed_cx_version(*m).second, std::string{"[[resource]]"});

    const std::string package = "[package]\nname = \"game\"\n";
    CHECK_ERR(load(dir, package + "[resource]\nfiles = [\"a\"]\n"));             // not an array
    CHECK_ERR(load(dir, package + "[[resource]]\nto = \"assets\"\n"));           // no files
    CHECK_ERR(load(dir, package + "[[resource]]\nfiles = [\"../shared/*\"]\n")); // outside the package
    CHECK_ERR(load(dir, package + "[[resource]]\nfiles = [\"/etc/passwd\"]\n")); // absolute
    CHECK_ERR(
        load(dir, package + "[[resource]]\nfiles = [\"a\"]\nto = \"../up\"\n")); // outside the program's directory
    CHECK_ERR(load(dir, package + "[[resource]]\nfiles = [\"a\"]\nto = \"/opt\"\n"));
    CHECK_ERR(load(dir, package + "[[resource]]\nfiles = [\"a\"]\ntargets = [\"editor\"]\n")); // no kind
    CHECK_ERR(load(dir, package + "[[resource]]\nfiles = [\"a\"]\ntargets = [\"lib:x\"]\n"));
    CHECK_ERR(load(dir, "[package]\nname = \"game\"\nbuild = \"cmake\"\n[[resource]]\nfiles = [\"a\"]\n"));
}

TEST_CASE("manifest: c-flags, cxx-flags, interface-standard and c-standard") {
    TempDir dir;
    const auto m = load(dir, "[package]\nname = \"p\"\nstandard = 23\ninterface-standard = \"c++17\"\nc-standard = 11\n"
                             "[build]\nc-flags = [\"-fcommon\"]\ncxx-flags = [\"-fno-rtti\"]\n");
    REQUIRE_OK(m);
    CHECK_EQ(m->interface_standard, std::optional<int>{17});
    CHECK_EQ(m->public_standard(), 17);
    CHECK_EQ(m->c_standard, std::optional<int>{11});
    CHECK(m->build.c_flags == std::vector<std::string>{"-fcommon"});
    CHECK(m->build.cxx_flags == std::vector<std::string>{"-fno-rtti"});
    CHECK_EQ(needed_cx_version(*m).first.to_string(), "1.7.0");
    CHECK_EQ(needed_cx_version(*m).second, "package.interface-standard");

    const auto refused = [&](std::string_view package) -> std::string {
        const auto r = load(dir, std::format("[package]\nname = \"p\"\n{}", package));
        return r ? std::string{} : r.error().message();
    };
    CHECK(refused("standard = 17\ninterface-standard = 20\n").contains("is newer than `package.standard = 17`"));
    CHECK(refused("standard = 23\nimport-std = true\ninterface-standard = 20\n").contains("`import-std = true`"));
    CHECK(refused("interface-standard = 18\n").contains("unsupported"));
    CHECK(refused("interface-standard = \"x\"\n").contains("invalid `package.interface-standard` value"));
    CHECK(refused("language = \"c\"\nc-standard = 11\n").contains("use `standard`"));
    CHECK(refused("c-standard = 23.5\n").contains("`package.c-standard` must be a number"));
    // C++98 is older than every later standard, whatever its number.
    CHECK(refused("standard = 98\ninterface-standard = 11\n").contains("newer than"));
    CHECK_OK(load(dir, "[package]\nname = \"p\"\nstandard = 11\ninterface-standard = 98\n"));
    CHECK_OK(load(dir, "[package]\nname = \"p\"\nlanguage = \"c\"\nstandard = 17\ninterface-standard = 99\n"));
}
