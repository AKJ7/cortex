/**
 * @file test_toolchain.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `[toolchain]`/`[target.*]` resolution and managed compilers.
 */
#include "test.hpp"

#include "cx/buildsys/compilers.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/config/config.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <random>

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

Result<Manifest> load(const TempDir& dir, std::string_view extra) {
    return fs::write_file(dir.path / "cx.toml", std::format("[package]\nname = \"p\"\n{}", extra)).and_then([&] {
        return load_manifest(dir.path);
    });
}

config::Config config_of(std::string_view text) {
    auto table = toml::parse(text);
    auto merged = config::merge({{.origin = "test", .table = table ? *table : toml::Table{}, .base = "/cfg"}});
    return merged ? *merged : config::Config{};
}

/// Unsets (or sets) an environment variable (CI sets CC and CXX) and restores it afterwards.
class Unset {
public:
    explicit Unset(std::string name, const char* value = nullptr) : name_(std::move(name)) {
        if (const char* old = std::getenv(name_.c_str())) {
            old_ = old;
        }
        set(value);
    }
    ~Unset() { set(old_ ? old_->c_str() : nullptr); }
    Unset(const Unset&) = delete;
    Unset& operator=(const Unset&) = delete;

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

// A program that exists everywhere the tests run, standing in for a compiler.
#ifdef _WIN32
constexpr std::string_view kProgram = "cmd";
#else
constexpr std::string_view kProgram = "sh";
#endif

} // namespace

TEST_CASE("toolchain: manifest, then config, then the environment") {
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir dir;
    (void)fs::write_file(dir.path / "cmake" / "arm.cmake", "\n");
    const auto m = load(dir, std::format(R"(
[toolchain]
cxx = "{0}"
min-version = "14"

[target.aarch64-linux-gnu]
cmake-toolchain-file = "cmake/arm.cmake"
runner = "qemu-aarch64 -L /sysroot"
)",
                                         kProgram));
    REQUIRE_OK(m);
    const auto plain = resolve_toolchain(*m, config::Config{}, std::nullopt);
    REQUIRE_OK(plain);
    CHECK(plain->cxx.has_value());
    CHECK_EQ(plain->min_version, std::optional<std::string>{"14"});
    CHECK(!plain->triple);
    CHECK_EQ(plain->output_dir("t", "debug"), std::filesystem::path{"t"} / "debug");

    const auto cross = resolve_toolchain(*m, config::Config{}, "aarch64-linux-gnu");
    REQUIRE_OK(cross);
    CHECK_EQ(cross->toolchain_file, std::optional{dir.path / "cmake" / "arm.cmake"});
    CHECK(cross->runner == std::vector<std::string>{"qemu-aarch64", "-L", "/sysroot"});
    CHECK_EQ(cross->output_dir("t", "debug"), std::filesystem::path{"t"} / "aarch64-linux-gnu" / "debug");
    bool emulator = false;
    for (const auto& arg : cross->cmake_args()) {
        emulator = emulator || arg == "-DCMAKE_CROSSCOMPILING_EMULATOR=qemu-aarch64;-L;/sysroot";
    }
    CHECK(emulator);

    // The configuration files win over cx.toml.
    const auto cfg = config_of("[toolchain]\nmin-version = \"16\"\n[target.aarch64-linux-gnu]\nrunner = [\"emu\"]\n");
    const auto overridden = resolve_toolchain(*m, cfg, "aarch64-linux-gnu");
    REQUIRE_OK(overridden);
    CHECK_EQ(overridden->min_version, std::optional<std::string>{"16"});
    CHECK(overridden->runner == std::vector<std::string>{"emu"});
}

TEST_CASE("toolchain: CMAKE_TOOLCHAIN_FILE in the environment") {
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir dir;
    const auto from_env = dir.path / "env.cmake";
    REQUIRE_OK(fs::write_file(from_env, ""));
    REQUIRE_OK(fs::write_file(dir.path / "arm.cmake", ""));
    const auto m = load(dir, "[target.aarch64-linux-gnu]\ncmake-toolchain-file = \"arm.cmake\"\n"
                             "[target.x]\nrunner = \"emu\"\n");
    REQUIRE_OK(m);
    {
        const Unset file{"CMAKE_TOOLCHAIN_FILE", from_env.string().c_str()};
        const auto host = resolve_toolchain(*m, config::Config{}, std::nullopt);
        REQUIRE_OK(host);
        CHECK_EQ(host->toolchain_file, std::optional{from_env});
        CHECK(std::ranges::contains(host->cmake_args(), "-DCMAKE_TOOLCHAIN_FILE=" + from_env.generic_string()));
        // As with CMake's -D option, a target's own file wins.
        const auto own = resolve_toolchain(*m, config::Config{}, "aarch64-linux-gnu");
        REQUIRE_OK(own);
        CHECK_EQ(own->toolchain_file, std::optional{dir.path / "arm.cmake"});
        const auto none = resolve_toolchain(*m, config::Config{}, "x");
        REQUIRE_OK(none);
        CHECK_EQ(none->toolchain_file, std::optional{from_env});
    }
    // CMake runs in other directories, so what it inherits has to be absolute. (On Windows, a path on another
    // drive can't be relative.)
    const auto cwd = fs::current_path();
    REQUIRE_OK(cwd);
    if (cwd->root_name() == from_env.root_name()) {
        const auto relative = fs::relative(from_env, *cwd);
        REQUIRE_OK(relative);
        REQUIRE(relative->is_relative());
        const Unset file{"CMAKE_TOOLCHAIN_FILE", relative->string().c_str()};
        const auto host = resolve_toolchain(*m, config::Config{}, std::nullopt);
        REQUIRE_OK(host);
        REQUIRE(host->toolchain_file.has_value());
        CHECK(host->toolchain_file->is_absolute());
        const char* inherited = std::getenv("CMAKE_TOOLCHAIN_FILE");
        REQUIRE(inherited != nullptr);
        CHECK_EQ(std::filesystem::path{inherited}, *host->toolchain_file);
    }
    const Unset missing{"CMAKE_TOOLCHAIN_FILE", "no-such-file.cmake"};
    const auto failed = resolve_toolchain(*m, config::Config{}, std::nullopt);
    REQUIRE(!failed);
    CHECK(failed.error().message().contains("`CMAKE_TOOLCHAIN_FILE` names a file that doesn't exist"));
}

TEST_CASE("toolchain: errors") {
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir dir;
    const auto unknown_compiler = load(dir, "[toolchain]\ncxx = \"no-such-compiler-xyz\"\n");
    REQUIRE_OK(unknown_compiler);
    const auto missing = resolve_toolchain(*unknown_compiler, config::Config{}, std::nullopt);
    REQUIRE(!missing);
    CHECK(missing.error().message().find("`no-such-compiler-xyz` (`toolchain.cxx`) was not found") !=
          std::string::npos);
    const auto plain = load(dir, "");
    REQUIRE_OK(plain);
    const auto triple = resolve_toolchain(*plain, config::Config{}, "riscv64-elf");
    REQUIRE(!triple);
    CHECK(triple.error().message().find("unknown target `riscv64-elf`") != std::string::npos);
    CHECK_ERR(load(dir, "[toolchain]\nmin-version = \"new\"\n"));
    CHECK_ERR(load(dir, "[target.\"bad triple\"]\nsysroot = \"/x\"\n"));
    CHECK_ERR(load(dir, "[target.x]\nrunner = 3\n"));
    CHECK_ERR(load(dir, "[target.x]\ncmake-toolchain-file = \"missing.cmake\"\n").and_then([](const Manifest& m) {
        return resolve_toolchain(m, config::Config{}, "x");
    }));
}

TEST_CASE("compilers: specs and versions") {
    auto system = compilers::parse_spec("system");
    REQUIRE_OK(system);
    CHECK(system->system());
    CHECK(!system->managed());
    auto msvc = compilers::parse_spec("msvc");
    REQUIRE_OK(msvc);
    CHECK(msvc->family == std::optional{compilers::Family::Msvc});
    CHECK(!msvc->managed());
    for (const auto* text : {"clang", "clang@22", "clang@22.1", "clang@22.1.8", "clang-cl", "clang-cl@22", "gcc@14"}) {
        auto spec = compilers::parse_spec(text);
        REQUIRE_OK(spec);
        CHECK(spec->managed());
        CHECK_EQ(spec->text(), std::string{text});
    }
    for (const auto* text :
         {"", "clang@", "clang@x", "clang@22.", "clang@1.2.3.4", "icc@1", "msvc@17", "Clang@22", "clang-cl@"}) {
        CHECK_ERR(compilers::parse_spec(text));
    }
    // clang-cl is another driver of the same releases.
    const auto clang_cl = compilers::parse_spec("clang-cl@22");
    REQUIRE_OK(clang_cl);
    CHECK(clang_cl->clang_cl);
    CHECK(clang_cl->family == std::optional{compilers::Family::Clang});
    CHECK(compilers::matches("", "22.1.8"));
    CHECK(compilers::matches("22", "22.1.8"));
    CHECK(compilers::matches("22.1", "22.1.8"));
    CHECK(compilers::matches("22.1.8", "22.1.8"));
    CHECK(!compilers::matches("2", "22.1.8"));
    CHECK(!compilers::matches("22.1.80", "22.1.8"));
    CHECK(!compilers::matches("22.1.8.1", "22.1.8"));
    CHECK(compilers::older("9.0.1", "10.0.0"));
    CHECK(compilers::older("22.1.7", "22.1.8"));
    CHECK(!compilers::older("22.1.8", "22.1.8"));
}

TEST_CASE("compilers: choosing among installed and pinned releases") {
    const auto release = [](compilers::Family family, std::string version, std::string platform) {
        return compilers::Release{.family = family,
                                  .version = std::move(version),
                                  .platform = std::move(platform),
                                  .url = "https://example.invalid/x.tar.xz",
                                  .sha256 = std::string(64, '0'),
                                  .min_glibc = ""};
    };
    const std::vector<compilers::Release> pinned{
        release(compilers::Family::Clang, "21.1.8", "linux-x86_64"),
        release(compilers::Family::Clang, "22.1.8", "linux-x86_64"),
        release(compilers::Family::Clang, "23.1.5", "linux-x86_64"),
        release(compilers::Family::Clang, "23.1.6", "macos-aarch64"),
    };
    const std::vector<compilers::Installed> installed{
        {.family = compilers::Family::Clang, .version = "22.1.3", .dir = "/c/clang-22.1.3"},
        {.family = compilers::Family::Clang, .version = "22.1.5", .dir = "/c/clang-22.1.5"},
    };
    const auto spec = [](std::string_view text) { return *compilers::parse_spec(text); };

    // The newest installed release that matches wins over a newer pinned one.
    auto chosen = compilers::choose(spec("clang@22"), installed, pinned, "linux-x86_64");
    REQUIRE_OK(chosen);
    REQUIRE(chosen->installed.has_value());
    CHECK_EQ(chosen->installed->version, std::string{"22.1.5"});
    // Else the newest pinned release for this platform.
    auto download = compilers::choose(spec("clang"), {}, pinned, "linux-x86_64");
    REQUIRE_OK(download);
    REQUIRE(download->download.has_value());
    CHECK_EQ(download->download->version, std::string{"23.1.5"});
    auto exact = compilers::choose(spec("clang@21.1.8"), installed, pinned, "linux-x86_64");
    REQUIRE_OK(exact);
    REQUIRE(exact->download.has_value());
    CHECK_EQ(exact->download->version, std::string{"21.1.8"});

    // Nothing matches: the message lists what there is.
    auto none = compilers::choose(spec("clang@19"), installed, pinned, "linux-x86_64");
    REQUIRE(!none);
    CHECK(none.error().message().find("23.1.5, 22.1.8, 21.1.8") != std::string::npos);
    auto gcc = compilers::choose(spec("gcc@14"), installed, pinned, "linux-x86_64");
    REQUIRE(!gcc);
    CHECK(gcc.error().message().find("toolchain.compiler = \"system\"") != std::string::npos);
    CHECK_ERR(compilers::choose(spec("clang@22"), {}, pinned, "freebsd-x86_64"));
}

TEST_CASE("compilers: the test table") {
    auto table = compilers::parse_table(R"(
[[release]]
family = "gcc"
version = "14.2.0"
platform = "linux-x86_64"
url = "http://127.0.0.1/gcc.tar.xz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"
min-glibc = "2.17"
)");
    REQUIRE_OK(table);
    REQUIRE(table->size() == 1);
    CHECK((*table)[0].family == compilers::Family::Gcc);
    CHECK_EQ((*table)[0].min_glibc, std::string{"2.17"});
    CHECK_ERR(compilers::parse_table("[[release]]\nfamily = \"icc\"\n"));
    CHECK_ERR(compilers::parse_table("[[release]]\nfamily = \"clang\"\nversion = \"1\"\nurl = \"u\"\n"));
}

TEST_CASE("compilers: `toolchain.compiler` in cx.toml") {
    TempDir dir;
    auto m = load(dir, "[toolchain]\ncompiler = \"clang@22\"\n");
    REQUIRE_OK(m);
    CHECK_EQ(m->toolchain.compiler, std::optional<std::string>{"clang@22"});
    CHECK_ERR(load(dir, "[toolchain]\ncompiler = \"clang@twenty\"\n"));
    auto both = load(dir, "[toolchain]\ncompiler = \"clang@22\"\ncxx = \"g++\"\n");
    REQUIRE(!both);
    CHECK(both.error().message().find("can't be set together") != std::string::npos);
}

TEST_CASE("compilers: precedence and installed releases") {
    const auto platform = provision::host_platform();
    if (!platform) {
        return; // no managed compilers here
    }
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir home;
    const Unset cx_home{"CX_HOME", home.path.string().c_str()};
    // A fake installed release: the marker and the two compilers are what counts.
    const auto release = home.path / "toolchains" / std::format("clang-99.1.0-{}", *platform);
    const std::string exe = platform->starts_with("windows") ? ".exe" : "";
    REQUIRE_OK(fs::write_file(release / ".cx-toolchain.toml", "family = \"clang\"\n"));
    REQUIRE_OK(fs::write_file(release / "bin" / ("clang" + exe), ""));
    REQUIRE_OK(fs::write_file(release / "bin" / ("clang++" + exe), ""));
    auto have = compilers::installed();
    REQUIRE_OK(have);
    REQUIRE(have->size() == 1);
    CHECK_EQ((*have)[0].version, std::string{"99.1.0"});

    TempDir dir;
    const auto m = load(dir, "[toolchain]\ncompiler = \"clang@99\"\n");
    REQUIRE_OK(m);
    // Installed, so even `--locked` (CachedOnly) uses it.
    auto managed = resolve_toolchain(*m, config::Config{}, std::nullopt, compilers::Fetch::CachedOnly);
    REQUIRE_OK(managed);
    REQUIRE(managed->managed.has_value());
    CHECK_EQ(managed->cc, std::optional{release / "bin" / ("clang" + exe)});
    CHECK_EQ(managed->cxx, std::optional{release / "bin" / ("clang++" + exe)});
    CHECK(managed->compiler_origin.find("cx.toml") != std::string::npos);

    // The configuration wins over cx.toml: "system" turns the managed compiler off.
    auto system = resolve_toolchain(*m, config_of("[toolchain]\ncompiler = \"system\"\n"), std::nullopt);
    REQUIRE_OK(system);
    CHECK(!system->managed);
    CHECK(!system->cxx);
    // Per field: a configured `cc` replaces only the C compiler.
    auto cc_only = resolve_toolchain(*m, config_of(std::format("[toolchain]\ncc = \"{}\"\n", kProgram)), std::nullopt,
                                     compilers::Fetch::CachedOnly);
    REQUIRE_OK(cc_only);
    CHECK_EQ(cc_only->cc_key, std::string{"toolchain.cc"});
    CHECK_EQ(cc_only->cxx, std::optional{release / "bin" / ("clang++" + exe)});
    // CC and CXX win over everything; with both, the managed compiler isn't even looked up.
    const Unset env_cc{"CC", std::string{kProgram}.c_str()};
    const Unset env_cxx{"CXX", std::string{kProgram}.c_str()};
    const auto missing = load(dir, "[toolchain]\ncompiler = \"clang@98\"\n");
    REQUIRE_OK(missing);
    auto from_env = resolve_toolchain(*missing, config::Config{}, std::nullopt, compilers::Fetch::CachedOnly);
    REQUIRE_OK(from_env);
    CHECK(!from_env->managed);
    CHECK_EQ(from_env->cxx_key, std::string{"CXX"});
}

TEST_CASE("compilers: a release that isn't installed") {
    const auto platform = provision::host_platform();
    if (!platform) {
        return;
    }
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir home;
    const Unset cx_home{"CX_HOME", home.path.string().c_str()};
    TempDir dir;
    const auto m = load(dir, "[toolchain]\ncompiler = \"clang@22\"\n");
    REQUIRE_OK(m);
    // `cx metadata` and `cx tools list` look, but never download.
    auto ignored = resolve_toolchain(*m, config::Config{}, std::nullopt, compilers::Fetch::Ignore);
    REQUIRE_OK(ignored);
    CHECK(!ignored->managed);
    CHECK(!ignored->cxx);
    // Looking never fails, even where cx has nothing to download (as for Clang on macOS x86-64).
    const auto unknown = load(dir, "[toolchain]\ncompiler = \"clang@98\"\n");
    REQUIRE_OK(unknown);
    auto unknown_ignored = resolve_toolchain(*unknown, config::Config{}, std::nullopt, compilers::Fetch::Ignore);
    REQUIRE_OK(unknown_ignored);
    CHECK(!unknown_ignored->managed);
    CHECK(!unknown_ignored->cxx);
    CHECK(!resolve_toolchain(*unknown, config::Config{}, std::nullopt, compilers::Fetch::CachedOnly));
    // `--locked` fails with the command that installs it (or, where cx has no Clang 22
    // for this platform, says so).
    auto locked = resolve_toolchain(*m, config::Config{}, std::nullopt, compilers::Fetch::CachedOnly);
    CHECK(!locked);
}

TEST_CASE("compilers: cross compilers, sysroots and their signatures") {
    auto table = compilers::parse_table(R"(
keys = ["ed25519:AAAA"]
[[release]]
family = "gcc"
version = "15.2.0"
platform = "linux-x86_64"
target = "aarch64-linux-gnu"
url = "http://127.0.0.1/gcc-cross.tar.xz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"
signature = "ed25519:sig"

[[release]]
kind = "sysroot"
version = "1.2.5"
target = "x86_64-linux-musl"
url = "http://127.0.0.1/musl.tar.xz"
sha256 = "1111111111111111111111111111111111111111111111111111111111111111"
)");
    REQUIRE_OK(table);
    REQUIRE(table->size() == 2u);
    const auto& cross = (*table)[0];
    const auto& sysroot = (*table)[1];
    CHECK_EQ(cross.target, std::string{"aarch64-linux-gnu"});
    CHECK_EQ(cross.signature, std::string{"ed25519:sig"});
    CHECK(sysroot.sysroot);
    CHECK_EQ(sysroot.platform, std::string{"any"}); // a sysroot is the same on every host
    CHECK_ERR(compilers::parse_table("[[release]]\nkind = \"sysroot\"\nversion = \"1\"\nurl = \"u\"\nsha256 = \"" +
                                     std::string(64, '0') + "\"\n")); // no target

    // GCC and sysroots are built by the cx project, so they are signed; LLVM's releases aren't.
    CHECK(compilers::needs_signature(cross));
    CHECK(compilers::needs_signature(sysroot));
    compilers::Release llvm;
    llvm.family = compilers::Family::Clang;
    CHECK(!compilers::needs_signature(llvm));
    const auto statement = compilers::toolchain_statement(cross);
    CHECK(statement.contains("kind = gcc\n"));
    CHECK(statement.contains("target = aarch64-linux-gnu\n"));
    CHECK(statement.contains("sha256 = " + std::string(64, '0')));

    const auto spec = *compilers::parse_spec("gcc@15");
    // A cross compiler is chosen only for its target, never as the native compiler.
    CHECK_ERR(compilers::choose(spec, {}, *table, "linux-x86_64"));
    auto chosen = compilers::choose(spec, {}, *table, "linux-x86_64", "aarch64-linux-gnu");
    REQUIRE_OK(chosen);
    REQUIRE(chosen->download.has_value());
    CHECK_EQ(chosen->download->target, std::string{"aarch64-linux-gnu"});
    const auto none = compilers::choose(spec, {}, *table, "linux-x86_64", "riscv64-linux-gnu");
    REQUIRE(!none);
    CHECK(none.error().message().contains("targeting `riscv64-linux-gnu`"));
    auto musl = compilers::choose_sysroot("x86_64-linux-musl", {}, *table);
    REQUIRE_OK(musl);
    REQUIRE(musl->download.has_value());
    CHECK_EQ(musl->download->version, std::string{"1.2.5"});
    CHECK_ERR(compilers::choose_sysroot("aarch64-linux-musl", {}, *table));

    // A cross compiler's programs carry its target.
    const compilers::Installed installed{
        .family = compilers::Family::Gcc, .version = "15.2.0", .dir = "/t", .target = "aarch64-linux-gnu"};
    CHECK_EQ(compilers::c_compiler(installed).filename().string(),
             std::string{provision::host_platform().value_or("").starts_with("windows") ? "aarch64-linux-gnu-gcc.exe"
                                                                                        : "aarch64-linux-gnu-gcc"});
}

#ifndef _WIN32
TEST_CASE("toolchain: compilers that only exist on Windows") {
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir dir;
    for (const std::string name : {"msvc", "clang-cl@22"}) {
        const auto m = load(dir, std::format("[toolchain]\ncompiler = \"{}\"\n", name));
        REQUIRE_OK(m);
        const auto toolchain = resolve_toolchain(*m, config::Config{}, std::nullopt, compilers::Fetch::Ignore);
        REQUIRE(!toolchain);
        CHECK(toolchain.error().message().contains(
            std::format("`toolchain.compiler` is \"{}\", which only exists on Windows", name)));
    }
}

TEST_CASE("toolchain: MinGW-w64 targets use the cross compiler in PATH") {
    CHECK_EQ(compilers::mingw_processor("i686-w64-mingw32"), std::optional<std::string>{"i686"});
    CHECK(!compilers::mingw_processor("x86_64-pc-windows-msvc").has_value());
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir dir;
    const auto bin = dir.path / "bin";
    const Unset path{"PATH", bin.c_str()};
    const auto plain = load(dir, "");
    REQUIRE_OK(plain);
    const auto resolve = [&](const Manifest& m) {
        return resolve_toolchain(m, config::Config{}, "x86_64-w64-mingw32");
    };
    const auto add = [&](const std::string& name) {
        (void)fs::write_file(bin / name, "#!/bin/sh\n");
        std::error_code ec;
        std::filesystem::permissions(bin / name, std::filesystem::perms::owner_all, ec);
    };
    const auto missing = resolve(*plain);
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("`x86_64-w64-mingw32-gcc` was not found in PATH"));

    for (const auto* name : {"gcc", "clang++", "windres"}) {
        add(std::string{"x86_64-w64-mingw32-"} + name);
    }
    const auto found = resolve(*plain);
    REQUIRE_OK(found);
    CHECK_EQ(found->cc, std::optional{bin / "x86_64-w64-mingw32-gcc"});
    CHECK_EQ(found->cxx, std::optional{bin / "x86_64-w64-mingw32-clang++"}); // llvm-mingw
    CHECK(found->static_link);
    const auto args = found->cmake_args();
    CHECK(std::ranges::contains(args, std::string{"-DCMAKE_SYSTEM_NAME=Windows"}));
    CHECK(std::ranges::contains(args, std::string{"-DCMAKE_SYSTEM_PROCESSOR=x86_64"}));
    CHECK(std::ranges::contains(args, "-DCMAKE_RC_COMPILER=" + (bin / "x86_64-w64-mingw32-windres").string()));

    // A section can add a runner or link dynamically; one with compilers is the user's own toolchain.
    const auto section = load(dir, "[target.x86_64-w64-mingw32]\nrunner = \"wine\"\nstatic = false\n");
    REQUIRE_OK(section);
    const auto with_runner = resolve(*section);
    REQUIRE_OK(with_runner);
    CHECK_EQ(with_runner->runner, std::vector<std::string>{"wine"});
    CHECK(!with_runner->static_link);
    CHECK(with_runner->cc.has_value());
    add("my-gcc");
    const auto own = load(dir, "[target.x86_64-w64-mingw32]\ncc = \"my-gcc\"\ncxx = \"my-gcc\"\n");
    REQUIRE_OK(own);
    const auto users = resolve(*own);
    REQUIRE_OK(users);
    CHECK_EQ(users->cxx, std::optional{bin / "my-gcc"});
    CHECK(!users->static_link);
    CHECK(!users->cmake_defines.contains("CMAKE_SYSTEM_NAME"));
}
#endif

TEST_CASE("toolchain: managed targets and static musl programs") {
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    const auto musl = compilers::managed_target("x86_64-linux-musl");
    REQUIRE(musl.has_value());
    CHECK(musl->musl);
    CHECK_EQ(musl->processor, std::string{"x86_64"});
    CHECK(compilers::managed_target("aarch64-linux-gnu").has_value());
    CHECK(!compilers::managed_target("thumbv7em-none-eabihf").has_value());

    TempDir dir;
    const auto m = load(dir, std::format("[target.x86_64-linux-musl]\ncc = \"{0}\"\ncxx = \"{0}\"\n"
                                         "[target.aarch64-linux-gnu]\ncc = \"{0}\"\ncxx = \"{0}\"\n",
                                         kProgram));
    REQUIRE_OK(m);
    const auto statically = resolve_toolchain(*m, config::Config{}, "x86_64-linux-musl");
    REQUIRE_OK(statically);
    CHECK(statically->static_link);
    CHECK(std::ranges::contains(statically->cmake_args(), std::string{"-DCX_STATIC=ON"}));
    const auto gnu = resolve_toolchain(*m, config::Config{}, "aarch64-linux-gnu");
    REQUIRE_OK(gnu);
    CHECK(!gnu->static_link);
    // `static = false` wins, from the configuration too.
    const auto dynamic =
        resolve_toolchain(*m, config_of("[target.x86_64-linux-musl]\nstatic = false\n"), "x86_64-linux-musl");
    REQUIRE_OK(dynamic);
    CHECK(!dynamic->static_link);

    // Without a section, a managed target needs a managed compiler.
    const auto plain = load(dir, "");
    REQUIRE_OK(plain);
    const auto unmanaged = resolve_toolchain(*plain, config::Config{}, "x86_64-linux-musl");
    REQUIRE(!unmanaged);
    CHECK(unmanaged.error().message().contains("compiler = \"gcc@15\""));
}
