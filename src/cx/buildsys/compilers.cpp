/**
 * @file compilers.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Managed compilers: the pinned LLVM releases, choosing, downloading and unpacking them.
 */
#include "cx/buildsys/compilers.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/buildsys/toolchain_pins.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/registry/index.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <random>
#include <ranges>
#include <span>
#include <system_error>
#include <utility>

namespace cx::compilers {
namespace {

using std::filesystem::path;

struct Pin {
    Family family;
    std::string_view version;
    std::string_view platform;
    std::string_view url;
    std::string_view sha256;
    std::string_view min_glibc;
};

// The pinned LLVM releases: the newest patch release of each recent major with archives
// for every platform cx has downloads for (LLVM builds no macOS x86-64 archives since 20).
// To add one, take the `.tar.xz` assets of https://github.com/llvm/llvm-project/releases
// (`LLVM-<v>-Linux-X64`, `-Linux-ARM64`, `-macOS-ARM64`, `clang+llvm-<v>-x86_64-pc-windows-msvc`
// and `-aarch64-pc-windows-msvc`) and their SHA-256 from the release API's `digest` fields
// (`gh api repos/llvm/llvm-project/releases/tags/llvmorg-<v>`). The Linux archives are built
// on Ubuntu 22.04 (`.github/workflows/release-binaries.yml`), hence glibc 2.35.
#define CX_LLVM(v) "https://github.com/llvm/llvm-project/releases/download/llvmorg-" v "/"
constexpr std::array<Pin, 20> kPins{{
    {Family::Clang, "23.1.5", "linux-x86_64", CX_LLVM("23.1.5") "LLVM-23.1.5-Linux-X64.tar.xz",
     "f72edb0b36580ece7f52e23858f00c18fad4e87395ea7ad05d7e55c39f8fc78a", "2.35"},
    {Family::Clang, "23.1.5", "linux-aarch64", CX_LLVM("23.1.5") "LLVM-23.1.5-Linux-ARM64.tar.xz",
     "44f1e4b7a125b2763d56386a199928dd57ec32e151cc6042dce2f7b0da7bb651", "2.35"},
    {Family::Clang, "23.1.5", "macos-aarch64", CX_LLVM("23.1.5") "LLVM-23.1.5-macOS-ARM64.tar.xz",
     "aba592b4a15e8f90c634c5367b51ec8418b8bcd2829865db331a17dc9418dcff", ""},
    {Family::Clang, "23.1.5", "windows-x86_64", CX_LLVM("23.1.5") "clang%2Bllvm-23.1.5-x86_64-pc-windows-msvc.tar.xz",
     "62fdada7f6fa2b73856486dfbbdba3d2c1882991621615bcb55c60207611c6d4", ""},
    {Family::Clang, "23.1.5", "windows-aarch64", CX_LLVM("23.1.5") "clang%2Bllvm-23.1.5-aarch64-pc-windows-msvc.tar.xz",
     "f06382f2c99c68a4e80f7044446df1fcf52bc3cc05158626bd0b966d51a5369a", ""},
    {Family::Clang, "22.1.8", "linux-x86_64", CX_LLVM("22.1.8") "LLVM-22.1.8-Linux-X64.tar.xz",
     "df0e1ecf16caf3489a272a5eea4eec9b0d82878f6477fa309504f918a0006384", "2.35"},
    {Family::Clang, "22.1.8", "linux-aarch64", CX_LLVM("22.1.8") "LLVM-22.1.8-Linux-ARM64.tar.xz",
     "805efad2bb91cb4967fa569e0881d10c0f69c04461cf671cccbae19f547acc34", "2.35"},
    {Family::Clang, "22.1.8", "macos-aarch64", CX_LLVM("22.1.8") "LLVM-22.1.8-macOS-ARM64.tar.xz",
     "f260f4f7c0d430828a81ae8a3826a1d63fc0963ec2459489308cc23b1f7eab4f", ""},
    {Family::Clang, "22.1.8", "windows-x86_64", CX_LLVM("22.1.8") "clang%2Bllvm-22.1.8-x86_64-pc-windows-msvc.tar.xz",
     "d96c2cc1736f4eb7fa43cb9bbdf56d93551a9ae0a9aadb9c99c3c3b2b712a234", ""},
    {Family::Clang, "22.1.8", "windows-aarch64", CX_LLVM("22.1.8") "clang%2Bllvm-22.1.8-aarch64-pc-windows-msvc.tar.xz",
     "de718c58ebbc5f61d58c17b90457fcf42983bc2c4a4aba3e010d108713bfd7f1", ""},
    {Family::Clang, "21.1.8", "linux-x86_64", CX_LLVM("21.1.8") "LLVM-21.1.8-Linux-X64.tar.xz",
     "b3b7f2801d15d50736acea3c73982994d025b01c2f035b91ae3b49d1b575732b", "2.35"},
    {Family::Clang, "21.1.8", "linux-aarch64", CX_LLVM("21.1.8") "LLVM-21.1.8-Linux-ARM64.tar.xz",
     "65ce0b329514e5643407db2d02a5bd34bf33d159055dafa82825c8385bd01993", "2.35"},
    {Family::Clang, "21.1.8", "macos-aarch64", CX_LLVM("21.1.8") "LLVM-21.1.8-macOS-ARM64.tar.xz",
     "b95bdd32a33a81ee4d40363aaeb26728a26783fcef26a4d80f65457433ea4669", ""},
    {Family::Clang, "21.1.8", "windows-x86_64", CX_LLVM("21.1.8") "clang%2Bllvm-21.1.8-x86_64-pc-windows-msvc.tar.xz",
     "749d22f565fcd5718dbed06512572d0e5353b502c03fe1f7f17ee8b8aca21a47", ""},
    {Family::Clang, "21.1.8", "windows-aarch64", CX_LLVM("21.1.8") "clang%2Bllvm-21.1.8-aarch64-pc-windows-msvc.tar.xz",
     "f214b1226d8de005b5f691dd29d9dfea2b49e22d0de445429916173dbb626f7f", ""},
    {Family::Clang, "20.1.8", "linux-x86_64", CX_LLVM("20.1.8") "LLVM-20.1.8-Linux-X64.tar.xz",
     "1ead36b3dfcb774b57be530df42bec70ab2d239fbce9889447c7a29a4ddc1ae6", "2.35"},
    {Family::Clang, "20.1.8", "linux-aarch64", CX_LLVM("20.1.8") "LLVM-20.1.8-Linux-ARM64.tar.xz",
     "b855cc17d935fdd83da82206b7a7cfc680095efd1e9e8182c4a05e761958bef8", "2.35"},
    {Family::Clang, "20.1.8", "macos-aarch64", CX_LLVM("20.1.8") "LLVM-20.1.8-macOS-ARM64.tar.xz",
     "a9a22f450d35f1f73cd61ab6a17c6f27d8f6051d56197395c1eb397f0c9bbec4", ""},
    {Family::Clang, "20.1.8", "windows-x86_64", CX_LLVM("20.1.8") "clang%2Bllvm-20.1.8-x86_64-pc-windows-msvc.tar.xz",
     "f229769f11d6a6edc8ada599c0cda964b7dee6ab1a08c6cf9dd7f513e85b107f", ""},
    {Family::Clang, "20.1.8", "windows-aarch64", CX_LLVM("20.1.8") "clang%2Bllvm-20.1.8-aarch64-pc-windows-msvc.tar.xz",
     "0df3e81e8fe26370dd2b60b9e009d81cd130d3fdc41b257434aa663c5d9f0c13", ""},
}};
#undef CX_LLVM

// What is unpacked from an LLVM release. Every LLVM program is linked statically, so an
// archive unpacks to 10 GB, almost all of it tools a C/C++ build never runs (MLIR, Flang,
// LLDB, BOLT, the LLVM developer tools) and libraries for building against LLVM. Kept:
// the compiler drivers, the linker, the binutils replacements CMake and the sanitizers
// use, the coverage and debug-info tools, the developer tools (`cx fmt`, `cx lint`,
// clangd, clang-scan-deps for modules), Clang's resource directory (its headers and
// runtimes), and libc++/libunwind with their headers.
const std::vector<std::string>& llvm_keep() {
    static const std::vector<std::string> patterns = [] {
        std::vector<std::string> out;
        for (std::string_view program : {"clang",         "clang++",         "clang-cl",
                                         "clang-cpp",     "clang-?",         "clang-??",
                                         "lld",           "ld.lld",          "ld64.lld",
                                         "lld-link",      "wasm-ld",         "llvm-ar",
                                         "llvm-ranlib",   "llvm-lib",        "llvm-dlltool",
                                         "llvm-nm",       "llvm-objcopy",    "llvm-strip",
                                         "llvm-objdump",  "llvm-otool",      "llvm-readobj",
                                         "llvm-readelf",  "llvm-size",       "llvm-strings",
                                         "llvm-cxxfilt",  "llvm-symbolizer", "llvm-addr2line",
                                         "llvm-rc",       "llvm-windres",    "llvm-mt",
                                         "llvm-ml",       "llvm-ml64",       "llvm-install-name-tool",
                                         "llvm-profdata", "llvm-cov",        "llvm-dwp",
                                         "dsymutil",      "clang-format",    "git-clang-format",
                                         "clang-tidy",    "run-clang-tidy",  "clang-apply-replacements",
                                         "clangd",        "clang-scan-deps"}) {
            out.push_back(std::format("bin/{}", program));
            out.push_back(std::format("bin/{}.exe", program));
        }
        // share/libc++: the sources of libc++'s `std` module, for `import std`.
        for (std::string_view other : {"lib/clang", "lib/*-*-*/**", "lib/libc++*", "lib/libunwind*", "lib/libLTO.dylib",
                                       "include/c++", "include/*-*-*/c++/**", "share/libc++/**"}) {
            out.emplace_back(other);
        }
        return out;
    }();
    return patterns;
}

constexpr std::string_view kMarker = ".cx-toolchain.toml";

std::optional<Family> family_from(std::string_view text) {
    if (text == "clang") {
        return Family::Clang;
    }
    if (text == "gcc") {
        return Family::Gcc;
    }
    if (text == "msvc") {
        return Family::Msvc;
    }
    return std::nullopt;
}

std::string display_name(Family family) {
    switch (family) {
    case Family::Clang: return "Clang";
    case Family::Gcc: return "GCC";
    case Family::Msvc: return "MSVC";
    }
    return "";
}

std::vector<std::uint64_t> parts(std::string_view version) {
    std::vector<std::uint64_t> out;
    for (auto part : version | std::views::split('.')) {
        std::uint64_t n = 0;
        for (char c : std::string_view{part.begin(), part.end()}) {
            n = n * 10 + static_cast<std::uint64_t>(c - '0');
        }
        out.push_back(n);
    }
    return out;
}

bool valid_version(std::string_view version, std::size_t max_parts) {
    if (version.empty()) {
        return false;
    }
    std::size_t count = 0;
    for (auto part : version | std::views::split('.')) {
        const std::string_view text{part.begin(), part.end()};
        if (text.empty() || text.size() > 9 ||
            !std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; })) {
            return false;
        }
        ++count;
    }
    return count <= max_parts;
}

std::string dir_name(const Release& release) {
    if (release.sysroot) {
        return std::format("sysroot-{}-{}-{}", release.target, release.version, release.platform);
    }
    if (!release.target.empty()) {
        return std::format("{}-{}-{}-{}", name(release.family), release.version, release.target, release.platform);
    }
    return std::format("{}-{}-{}", name(release.family), release.version, release.platform);
}

/// "Clang 22.1.8", "GCC 15.2.0 for aarch64-linux-gnu", "the x86_64-linux-musl sysroot 1.2.5".
std::string describe(const Release& r);

std::string spec_for(Family family, std::string_view version) { return std::format("{}@{}", name(family), version); }

/// Where a release is downloaded from: its URL, or with `tools.mirror` set,
/// `<mirror>/<family>/<version>/<file name>` (like the tools; a directory works too).
std::string download_url(const Release& release) {
    const auto mirror = config::current().tools_mirror();
    if (!mirror || mirror->empty()) {
        return release.url;
    }
    std::string base = *mirror;
    while (base.ends_with('/')) {
        base.pop_back();
    }
    const std::string_view url{release.url};
    std::string file{url.substr(url.rfind('/') + 1)};
    // The `+` of LLVM's Windows archives is escaped in the URL, not in a mirror directory.
    for (std::size_t at = 0; (at = file.find("%2B", at)) != std::string::npos;) {
        file.replace(at, 3, "+");
    }
    return std::format("{}/{}/{}/{}", base, name(release.family), release.version, file);
}

std::string random_suffix() {
    std::random_device rd;
    return fs::hex((std::uint64_t{rd()} << 32) | rd());
}

/// SHA-256 of a file, read in pieces (local mirrors and test archives).
Result<std::string> hash_file(const path& file) {
    std::ifstream in{file, std::ios::binary};
    if (!in) {
        return fail("could not read `{}`", file.string());
    }
    Sha256 hash;
    std::string buffer(std::size_t{1} << 20, '\0');
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        if (in.bad()) {
            return fail("could not read `{}`", file.string());
        }
        hash.update(std::string_view{buffer.data(), static_cast<std::size_t>(in.gcount())});
    }
    return hash.hex();
}

/// Throttles progress lines to a few per second.
class ProgressLine {
public:
    ProgressLine(std::string verb, std::string what) : verb_(std::move(verb)), what_(std::move(what)) {}
    ~ProgressLine() {
        if (shown_) {
            term::clear_progress();
        }
    }
    ProgressLine(const ProgressLine&) = delete;
    ProgressLine& operator=(const ProgressLine&) = delete;

    void update(std::uint64_t done, std::uint64_t total) {
        const auto now = std::chrono::steady_clock::now();
        if (shown_ && now - last_ < std::chrono::milliseconds{200}) {
            return;
        }
        last_ = now;
        const auto amount = total > 0 ? std::format("{} of {}", cache::format_size(done), cache::format_size(total))
                                      : cache::format_size(done);
        shown_ = term::progress(verb_, std::format("{} ({})", what_, amount)) || shown_;
    }

private:
    std::string verb_;
    std::string what_;
    std::chrono::steady_clock::time_point last_{};
    bool shown_ = false;
};

Installed installed_at(const Release& release, const path& dir) {
    return Installed{.family = release.family,
                     .version = release.version,
                     .dir = dir,
                     .target = release.target,
                     .sysroot = release.sysroot};
}

std::string describe(const Release& r) {
    if (r.sysroot) {
        return std::format("the {} sysroot {}", r.target, r.version);
    }
    return std::format("{} {}{}", display_name(r.family), r.version, r.target.empty() ? "" : " for " + r.target);
}

/// The keys of a comma-separated `ed25519:<base64>` list.
Result<std::vector<signing::PublicKey>> parse_keys(std::string_view text, std::string_view what) {
    std::vector<signing::PublicKey> keys;
    for (auto part : text | std::views::split(',')) {
        std::string_view key{part.begin(), part.end()};
        while (!key.empty() && key.front() == ' ') {
            key.remove_prefix(1);
        }
        while (!key.empty() && key.back() == ' ') {
            key.remove_suffix(1);
        }
        if (key.empty()) {
            continue;
        }
        auto parsed = signing::parse_public_key(key);
        if (!parsed) {
            return fail("invalid key in {}: {}", what, parsed.error().message());
        }
        keys.push_back(*parsed);
    }
    return keys;
}

/// Checks a project-built release's signature before anything of it is unpacked.
Result<void> check_signature(const Release& release) {
    if (!needs_signature(release)) {
        return {};
    }
    if (release.signature.empty()) {
        return fail("{} has no signature, and cx only installs signed releases of the toolchains it builds",
                    describe(release));
    }
    return toolchain_keys().and_then([&](const std::vector<signing::PublicKey>& keys) -> Result<void> {
        if (keys.empty()) {
            return fail("{} can't be checked: this cx has no toolchain signing keys", describe(release));
        }
        // verify()'s own message is about registry indexes.
        return signing::verify(toolchain_statement(release), release.signature, keys, describe(release))
            .transform_error([&](const Error&) {
                return Error{std::format("the signature of {} doesn't match cx's toolchain keys, so the archive may "
                                         "have been tampered with; it was not installed",
                                         describe(release))};
            });
    });
}

} // namespace

std::string_view name(Family family) {
    switch (family) {
    case Family::Clang: return "clang";
    case Family::Gcc: return "gcc";
    case Family::Msvc: return "msvc";
    }
    return "";
}

std::string Spec::text() const {
    if (!family) {
        return "system";
    }
    const auto base = clang_cl ? std::string_view{"clang-cl"} : name(*family);
    return version.empty() ? std::string{base} : std::format("{}@{}", base, version);
}

Result<Spec> parse_spec(std::string_view text) {
    const auto hint = "expected \"system\", \"msvc\", or a family and a version such as \"clang@22\", "
                      "\"clang@22.1.8\", \"clang-cl@22\" (Windows) or \"gcc@14\"";
    if (text == "system") {
        return Spec{};
    }
    const auto at = text.find('@');
    const bool clang_cl = text.substr(0, at) == "clang-cl";
    const auto family = clang_cl ? std::optional{Family::Clang} : family_from(text.substr(0, at));
    if (!family) {
        return fail("unknown compiler `{}`; {}", text, hint);
    }
    Spec spec{.family = family, .version = "", .clang_cl = clang_cl};
    if (at != std::string_view::npos) {
        spec.version = std::string{text.substr(at + 1)};
        if (*family == Family::Msvc) {
            return fail("`{}`: cx finds the installed Visual Studio and takes no version for `msvc`; use \"msvc\"",
                        text);
        }
        if (!valid_version(spec.version, 3)) {
            return fail("`{}` has an invalid version; {}", text, hint);
        }
    }
    return spec;
}

bool matches(std::string_view prefix, std::string_view version) {
    if (prefix.empty()) {
        return true;
    }
    const auto want = parts(prefix);
    const auto have = parts(version);
    return want.size() <= have.size() && std::ranges::equal(want, std::span{have}.first(want.size()));
}

bool older(std::string_view a, std::string_view b) {
    auto x = parts(a);
    auto y = parts(b);
    const auto size = std::max(x.size(), y.size());
    x.resize(size, 0);
    y.resize(size, 0);
    return x < y;
}

bool needs_signature(const Release& release) { return release.sysroot || release.family == Family::Gcc; }

std::string toolchain_statement(const Release& r) {
    return std::format("cx-toolchain 1\nkind = {}\nversion = {}\nplatform = {}\ntarget = {}\nsha256 = {}\n",
                       r.sysroot ? std::string_view{"sysroot"} : name(r.family), r.version, r.platform, r.target,
                       r.sha256);
}

Result<std::vector<signing::PublicKey>> toolchain_keys() {
#ifndef NDEBUG
    if (const char* file = std::getenv("CX_TEST_COMPILERS"); file != nullptr && *file != '\0') {
        return toml::parse_file(file).and_then([](const toml::Table& table) -> Result<std::vector<signing::PublicKey>> {
            std::string list;
            if (const auto* keys = toml::find(table, "keys"); keys != nullptr && keys->is_array()) {
                for (const auto& key : keys->as_array()) {
                    if (key.is_string()) {
                        list += key.as_string() + ",";
                    }
                }
            }
            return parse_keys(list, "`CX_TEST_COMPILERS`");
        });
    }
#endif
    return parse_keys(kToolchainKeys, "the built-in toolchain keys");
}

std::optional<ManagedTarget> managed_target(std::string_view triple) {
    static const std::array<ManagedTarget, 6> kTargets{{{"x86_64-linux-musl", "x86_64", true},
                                                        {"aarch64-linux-musl", "aarch64", true},
                                                        {"x86_64-linux-gnu", "x86_64", false},
                                                        {"aarch64-linux-gnu", "aarch64", false},
                                                        {"armv7-linux-gnueabihf", "armv7", false},
                                                        {"riscv64-linux-gnu", "riscv64", false}}};
    const auto it = std::ranges::find(kTargets, triple, &ManagedTarget::triple);
    return it == kTargets.end() ? std::nullopt : std::optional{*it};
}

std::optional<std::string> mingw_processor(std::string_view triple) {
    for (std::string_view processor : {"x86_64", "i686", "aarch64"}) {
        if (triple == std::format("{}-w64-mingw32", processor)) {
            return std::string{processor};
        }
    }
    return std::nullopt;
}

Result<std::vector<Release>> parse_table(std::string_view text) {
    auto table = toml::parse(text, "CX_TEST_COMPILERS");
    if (!table) {
        return forward_error(table);
    }
    std::vector<Release> out;
    const auto* releases = toml::find(*table, "release");
    if (releases == nullptr) {
        return out;
    }
    if (!releases->is_array()) {
        return fail("`release` must be an array of tables");
    }
    for (const auto& entry : releases->as_array()) {
        if (!entry.is_table()) {
            return fail("`release` must be an array of tables");
        }
        const auto string = [&](std::string_view key) -> std::string {
            const auto* v = entry.find(key);
            return v != nullptr && v->is_string() ? v->as_string() : std::string{};
        };
        Release r{.family = Family::Gcc,
                  .version = string("version"),
                  .platform = string("platform"),
                  .url = string("url"),
                  .sha256 = string("sha256"),
                  .min_glibc = string("min-glibc"),
                  .target = string("target"),
                  .sysroot = string("kind") == "sysroot",
                  .signature = string("signature")};
        if (!r.sysroot) {
            const auto family = family_from(string("family"));
            if (!family || *family == Family::Msvc) {
                return fail("a release has an unknown `family` (`clang` or `gcc`)");
            }
            r.family = *family;
        } else if (r.target.empty()) {
            return fail("a sysroot needs a `target`");
        }
        if (!valid_version(r.version, 4) || r.url.empty() || r.sha256.size() != 64) {
            return fail("a release needs `version`, `url` and a 64-digit `sha256`");
        }
        if (r.platform.empty()) {
            r.platform = r.sysroot ? std::string{"any"} : std::string{provision::host_platform().value_or("")};
        }
        out.push_back(std::move(r));
    }
    return out;
}

Result<std::vector<Release>> pinned() {
#ifndef NDEBUG
    if (const char* file = std::getenv("CX_TEST_COMPILERS"); file != nullptr && *file != '\0') {
        return fs::read_file(file).and_then([](const std::string& text) { return parse_table(text); });
    }
#endif
    std::vector<Release> out;
    for (const auto& pin : kPins) {
        out.push_back({.family = pin.family,
                       .version = std::string{pin.version},
                       .platform = std::string{pin.platform},
                       .url = std::string{pin.url},
                       .sha256 = std::string{pin.sha256},
                       .min_glibc = std::string{pin.min_glibc}});
    }
    for (const auto& pin : kProjectPins) {
        out.push_back({.family = Family::Gcc,
                       .version = std::string{pin.version},
                       .platform = std::string{pin.platform},
                       .url = std::string{pin.url},
                       .sha256 = std::string{pin.sha256},
                       .min_glibc = std::string{pin.min_glibc},
                       .target = std::string{pin.target},
                       .sysroot = pin.kind == "sysroot",
                       .signature = std::string{pin.signature}});
    }
    return out;
}

Result<path> toolchains_dir() {
    return fs::cache_dir().transform([](const path& cache) { return cache / "toolchains"; });
}

Result<std::vector<Installed>> installed() {
    auto dir = toolchains_dir();
    if (!dir) {
        return forward_error(dir);
    }
    std::vector<Installed> out;
    const auto platform = provision::host_platform();
    if (!platform) {
        return out;
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it{*dir, ec}; !ec && it != std::filesystem::directory_iterator{};
         it.increment(ec)) {
        const auto file = it->path().filename().string();
        // "<family>-<version>[-<target>]-<platform>" or "sysroot-<target>-<version>-any", with a
        // marker written last that says what it is.
        if (file.starts_with('.') || !(file.ends_with(std::format("-{}", *platform)) || file.ends_with("-any")) ||
            !fs::exists(it->path() / kMarker)) {
            continue;
        }
        auto marker = toml::parse_file(it->path() / kMarker);
        if (!marker) {
            continue;
        }
        const auto text = [&](std::string_view key) {
            const auto* v = toml::find(*marker, key);
            return v != nullptr && v->is_string() ? v->as_string() : std::string{};
        };
        const bool sysroot = text("kind") == "sysroot";
        const auto family = family_from(text("family"));
        auto version = text("version");
        if (version.empty() && text("target").empty() && file.ends_with(std::format("-{}", *platform))) {
            // A marker without a version: a native release's name has it, "<family>-<version>-<platform>".
            const auto dash = file.find('-');
            version = file.substr(dash + 1, file.size() - platform->size() - dash - 2);
        }
        if ((!family && !sysroot) || !valid_version(version, 4)) {
            continue;
        }
        out.push_back({.family = family.value_or(Family::Gcc),
                       .version = std::move(version),
                       .dir = it->path(),
                       .target = text("target"),
                       .sysroot = sysroot});
    }
    std::ranges::sort(out, [](const Installed& a, const Installed& b) {
        if (a.family != b.family) {
            return a.family < b.family;
        }
        return older(b.version, a.version);
    });
    return out;
}

Result<Choice> choose(const Spec& spec, const std::vector<Installed>& have, const std::vector<Release>& releases,
                      std::string_view platform, std::string_view target) {
    if (!spec.managed()) {
        return fail("internal error: `{}` is not a managed compiler", spec.text());
    }
    const auto family = *spec.family;
    Choice choice;
    for (const auto& h : have) {
        if (h.family == family && !h.sysroot && h.target == target && matches(spec.version, h.version) &&
            (!choice.installed || older(choice.installed->version, h.version))) {
            choice.installed = h;
        }
    }
    if (choice.installed) {
        return choice;
    }
    std::vector<std::reference_wrapper<const Release>> offered;
    for (const auto& r : releases) {
        if (r.family == family && !r.sysroot && r.target == target && r.platform == platform) {
            offered.emplace_back(r);
        }
    }
    for (const auto& r : offered) {
        if (matches(spec.version, r.get().version) &&
            (!choice.download || older(choice.download->version, r.get().version))) {
            choice.download = r.get();
        }
    }
    if (choice.download) {
        return choice;
    }
    const auto use_system = "set `toolchain.compiler = \"system\"` and install the compiler yourself (`CC`/`CXX` or "
                            "`toolchain.cc`/`cxx` pick it)";
    const auto where = std::format("`{}`{}", platform.empty() ? "this platform" : platform,
                                   target.empty() ? std::string{} : std::format(" targeting `{}`", target));
    if (offered.empty() && family == Family::Gcc) {
        return fail("cx has no managed GCC releases for {} yet (GCC publishes no binaries, so the cx project builds "
                    "and signs its own); {}",
                    where,
                    target.empty()
                        ? use_system
                        : std::format("{}, with a `[target.{}]` section for your cross compiler", use_system, target));
    }
    if (offered.empty()) {
        return fail("cx has no {} releases for {}; {}", display_name(family), where, use_system);
    }
    std::ranges::sort(offered, [](const Release& a, const Release& b) { return older(b.version, a.version); });
    std::string list;
    for (const auto& r : offered) {
        list += std::format("{}{}", list.empty() ? "" : ", ", r.get().version);
    }
    const auto& newest = offered.front().get().version;
    return fail("no {} release matches `{}` on {}; cx can download {} {} (e.g. `toolchain.compiler = \"{}\"`)",
                display_name(family), spec.text(), where, display_name(family), list,
                spec_for(family, newest.substr(0, newest.find('.'))));
}

Result<Choice> choose_sysroot(std::string_view target, const std::vector<Installed>& have,
                              const std::vector<Release>& releases) {
    Choice choice;
    for (const auto& h : have) {
        if (h.sysroot && h.target == target && (!choice.installed || older(choice.installed->version, h.version))) {
            choice.installed = h;
        }
    }
    if (choice.installed) {
        return choice;
    }
    for (const auto& r : releases) {
        if (r.sysroot && r.target == target && (!choice.download || older(choice.download->version, r.version))) {
            choice.download = r;
        }
    }
    if (choice.download) {
        return choice;
    }
    return fail("cx has no sysroot for `{}` yet (the cx project builds and signs them); add a `[target.{}]` section "
                "with `sysroot` and your own compilers",
                target, target);
}

Result<InstallResult> install(const Release& release) {
    const auto platform = provision::host_platform();
    if (!(release.sysroot && release.platform == "any") && (!platform || release.platform != *platform)) {
        return fail("{} is built for `{}`, not for this platform", describe(release), release.platform);
    }
    auto root = toolchains_dir();
    if (!root) {
        return forward_error(root);
    }
    const auto dir = *root / dir_name(release);
    const auto installed_release = installed_at(release, dir);
    if (fs::exists(dir / kMarker)) {
        return InstallResult{.installed = installed_release, .fresh = false};
    }
    const auto spec = release.sysroot ? std::format("--sysroot {}", release.target)
                      : release.target.empty()
                          ? spec_for(release.family, release.version)
                          : std::format("{} --target {}", spec_for(release.family, release.version), release.target);
    // "clang v22.1.8", "gcc v15.2.0 (aarch64-linux-gnu)", "sysroot v1.2.5 (x86_64-linux-musl)".
    const auto label = std::format("{} v{}{}", release.sysroot ? std::string_view{"sysroot"} : name(release.family),
                                   release.version, release.target.empty() ? "" : " (" + release.target + ")");
    const auto url = download_url(release);
    const bool remote = http::is_http_url(url);
    if (remote && http::offline()) {
        return fail("{} is not installed and cx is offline; run `cx toolchain install {}` while online, or set "
                    "`toolchain.compiler = \"system\"`",
                    describe(release), spec);
    }
    // Official LLVM Linux builds need a recent glibc; say so before downloading gigabytes.
    if (!release.min_glibc.empty() && platform->starts_with("linux-")) {
        if (const auto glibc = process::glibc_version(); glibc && !provision::at_least(*glibc, release.min_glibc)) {
            return fail("{} needs glibc {} or newer, but this system has glibc {}; pick an older release in "
                        "`toolchain.compiler`, or set it to \"system\" and install the compiler yourself",
                        describe(release), release.min_glibc, *glibc);
        }
    }
    if (auto r = fs::create_directories(*root); !r) {
        return forward_error(r);
    }

    // The archive: downloaded next to the toolchains (they are gigabytes, so never in
    // memory), or a local file (a mirror directory or file:// URL).
    path archive;
    std::optional<path> downloaded;
    const auto cleanup_download = [&] {
        if (downloaded) {
            (void)fs::remove_file(*downloaded);
        }
    };
    if (remote) {
        downloaded = *root / std::format(".{}.{}.download", dir.filename().string(), random_suffix());
        archive = *downloaded;
        term::status("Downloading", "{}", label);
        http::Downloaded result;
        {
            ProgressLine line{"Downloading", label};
            auto fetched = http::download({.url = url}, archive,
                                          [&](std::uint64_t done, std::uint64_t total) { line.update(done, total); });
            if (!fetched) {
                cleanup_download();
                return forward_error(fetched);
            }
            result = *fetched;
        }
        if (!result.ok()) {
            cleanup_download();
            return fail("could not download {} from `{}` (HTTP {})", describe(release), url, result.status);
        }
        if (result.sha256 != release.sha256) {
            cleanup_download();
            return fail("the download of {} from `{}` has checksum sha256:{}, but cx expects sha256:{}; it was not "
                        "installed",
                        describe(release), url, result.sha256, release.sha256);
        }
    } else {
        archive = registry::file_url_path(url).value_or(path{url});
        auto sum = hash_file(archive);
        if (!sum) {
            return forward_error(sum);
        }
        if (*sum != release.sha256) {
            return fail("`{}` has checksum sha256:{}, but cx expects sha256:{} for {}; it was not installed",
                        archive.string(), *sum, release.sha256, describe(release));
        }
    }

    // The toolchains cx builds itself are signed too: checked before anything is unpacked.
    if (auto signed_ok = check_signature(release); !signed_ok) {
        cleanup_download();
        return forward_error(signed_ok);
    }
    // Unpack next to the final directory, then rename: another cx may be installing the
    // same release, and an interrupted unpack must not look installed.
    const auto staging = *root / std::format(".{}.{}", dir.filename().string(), random_suffix());
    const auto cleanup = [&] {
        (void)fs::remove_all(staging);
        cleanup_download();
    };
    term::status("Unpacking", "{}", label);
    std::uintmax_t archive_size = 0;
    {
        std::error_code ec;
        archive_size = std::filesystem::file_size(archive, ec);
    }
    auto unpacked =
        fs::create_directories(staging)
            .and_then([&]() -> Result<void> {
                std::ifstream in{archive, std::ios::binary};
                if (!in) {
                    return fail("could not read `{}`", archive.string());
                }
                ProgressLine line{"Unpacking", label};
                std::string buffer(std::size_t{1} << 20, '\0');
                std::uint64_t read = 0;
                const xz::Source source = [&]() -> Result<std::string_view> {
                    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                    if (in.bad()) {
                        return fail("could not read `{}`", archive.string());
                    }
                    read += static_cast<std::uint64_t>(in.gcount());
                    line.update(read, archive_size);
                    return std::string_view{buffer.data(), static_cast<std::size_t>(in.gcount())};
                };
                // Its pinned (or signed) SHA-256 was checked, and compilers are larger than any package.
                archive::ExtractOptions options{.strip_components = 1, .limits = archive::Limits::unlimited()};
                if (release.family == Family::Clang && !release.sysroot) {
                    options.keep = llvm_keep();
                }
                return archive::extract_tar_xz(source, staging, options);
            })
            .and_then([&]() -> Result<void> {
                const auto staged = installed_at(release, staging);
                const auto marker = std::format("family = \"{}\"\nversion = \"{}\"\nurl = \"{}\"\nsha256 = \"{}\"\n"
                                                "target = \"{}\"\nkind = \"{}\"\n",
                                                name(release.family), release.version, release.url, release.sha256,
                                                release.target, release.sysroot ? "sysroot" : "compiler");
                if (release.sysroot) {
                    return fs::write_file(staging / kMarker, marker);
                }
                for (const auto& compiler : {c_compiler(staged), cxx_compiler(staged)}) {
                    if (!fs::exists(compiler)) {
                        return fail("the archive has no `{}`",
                                    fs::relative(compiler, staging).value_or(compiler).generic_string());
                    }
                }
                // A compiler that can't start (an old C library, a damaged file) fails here, not in CMake.
                auto ran = process::run({cxx_compiler(staged).string(), "--version"},
                                        {.capture_stdout = true, .silence_stderr = true});
                if (!ran || !ran->ok()) {
                    return fail(
                        "the unpacked `{}` doesn't run on this system{}", cxx_compiler(staged).filename().string(),
                        release.min_glibc.empty() ? std::string{}
                                                  : std::format(" (it needs glibc {} or newer)", release.min_glibc));
                }
                return fs::write_file(staging / kMarker, marker);
            })
            .transform_error(context(std::format("could not install {} from `{}`", describe(release), url)));
    if (!unpacked) {
        cleanup();
        return forward_error(unpacked);
    }
    if (fs::exists(dir) && !fs::exists(dir / kMarker)) {
        (void)fs::remove_all(dir); // left over from an older, incomplete install
    }
    std::error_code ec;
    std::filesystem::rename(staging, dir, ec);
    cleanup();
    if (ec && !fs::exists(dir / kMarker)) {
        return fail("could not move {} into `{}`: {}", describe(release), dir.string(), ec.message());
    }
    // (If the rename failed because another cx finished first, its copy is used.)
    term::status("Installed", "{} in `{}`", label, dir.string());
    return InstallResult{.installed = installed_release, .fresh = true};
}

namespace {

/// What resolve() and resolve_sysroot() do with a choice: use, refuse or download it.
Result<std::optional<Installed>> use_choice(Result<Choice> choice, Fetch fetch, std::string_view origin,
                                            std::string_view wanted) {
    if (!choice && fetch == Fetch::Ignore) {
        // Only looking (`cx metadata`, `cx tools list`): nothing installed is not an error, even where cx has
        // nothing to download (e.g. Clang on macOS x86-64). `cx tools list` explains why itself.
        return std::optional<Installed>{};
    }
    if (!choice) {
        return std::unexpected(Error{std::format("{} ({})", choice.error().message(), origin)});
    }
    if (choice->installed) {
        cache::touch(choice->installed->dir); // for `cx cache gc`
        return choice->installed;
    }
    if (fetch == Fetch::Ignore) {
        return std::optional<Installed>{};
    }
    const auto& r = *choice->download;
    const auto exact = r.sysroot          ? std::format("--sysroot {}", r.target)
                       : r.target.empty() ? spec_for(r.family, r.version)
                                          : std::format("{} --target {}", spec_for(r.family, r.version), r.target);
    if (fetch == Fetch::CachedOnly) {
        return fail("{} (`{}`, {}) is not installed, and `--locked` never downloads a compiler; run `cx toolchain "
                    "install {}` first",
                    describe(r), wanted, origin, exact);
    }
    if (http::offline() && http::is_http_url(download_url(r))) {
        return fail("{} (`{}`, {}) is not installed and cx is offline; run `cx toolchain install {}` while "
                    "online, or set `toolchain.compiler = \"system\"`",
                    describe(r), wanted, origin, exact);
    }
    return install(r).transform([](InstallResult result) {
        cache::touch(result.installed.dir);
        return std::optional<Installed>{std::move(result.installed)};
    });
}

} // namespace

Result<std::optional<Installed>> resolve(const Spec& spec, Fetch fetch, std::string_view origin,
                                         std::string_view target) {
    auto have = installed();
    if (!have) {
        return forward_error(have);
    }
    auto releases = pinned();
    if (!releases) {
        return forward_error(releases);
    }
    return use_choice(choose(spec, *have, *releases, provision::host_platform().value_or(""), target), fetch, origin,
                      spec.text());
}

Result<std::optional<Installed>> resolve_cross(std::string_view target, Fetch fetch) {
    auto have = installed();
    auto releases = pinned();
    if (!have || !releases) {
        return std::unexpected(!have ? have.error() : releases.error());
    }
    const Spec spec{.family = Family::Gcc, .version = ""};
    auto choice = choose(spec, *have, *releases, provision::host_platform().value_or(""), target);
    if (!choice) {
        return std::optional<Installed>{}; // no release for this machine and target
    }
    return use_choice(std::move(choice), fetch, std::format("for `{}`", target), spec.text());
}

Result<std::optional<Installed>> resolve_sysroot(std::string_view target, Fetch fetch, std::string_view origin) {
    auto have = installed();
    if (!have) {
        return forward_error(have);
    }
    auto releases = pinned();
    if (!releases) {
        return forward_error(releases);
    }
    return use_choice(choose_sysroot(target, *have, *releases), fetch, origin, std::format("{} sysroot", target));
}

path program(const Installed& release, std::string_view name) {
    const auto file = release.target.empty() ? std::string{name} : std::format("{}-{}", release.target, name);
#ifdef _WIN32
    return release.dir / "bin" / (file + ".exe");
#else
    return release.dir / "bin" / file;
#endif
}

path c_compiler(const Installed& release) { return program(release, release.family == Family::Gcc ? "gcc" : "clang"); }

path cxx_compiler(const Installed& release) {
    return program(release, release.family == Family::Gcc ? "g++" : "clang++");
}

Result<msvc::Installation> find_visual_studio(std::string_view wanted) {
#ifdef _WIN32
    std::optional<path> vswhere;
    if (const char* pf = std::getenv("ProgramFiles(x86)"); pf != nullptr && *pf != '\0') {
        const auto candidate = path{pf} / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
        if (fs::is_regular_file(candidate)) {
            vswhere = candidate;
        }
    }
    if (!vswhere) {
        vswhere = process::find_program("vswhere");
    }
    const auto hint = "install Visual Studio (or its Build Tools) with the \"Desktop development with C++\" workload "
                      "(https://visualstudio.microsoft.com/downloads/)";
    if (!vswhere) {
        return fail("`toolchain.compiler` is \"{}\", but there is no Visual Studio (`vswhere.exe` was not found); {}",
                    wanted, hint);
    }
#if defined(_M_ARM64)
    const std::string component = "Microsoft.VisualStudio.Component.VC.Tools.ARM64";
#else
    const std::string component = "Microsoft.VisualStudio.Component.VC.Tools.x86.x64";
#endif
    return process::run_checked(
               {vswhere->string(), "-products", "*", "-requires", component, "-format", "json", "-utf8"},
               {.capture_stdout = true, .silence_stderr = true})
        .and_then([](const process::Output& out) { return msvc::parse_vswhere(out.stdout_text); })
        .and_then([&](std::optional<msvc::Installation> found) -> Result<msvc::Installation> {
            if (!found) {
                return fail("`toolchain.compiler` is \"{}\", but `vswhere` found no Visual Studio with the C++ tools; "
                            "{}",
                            wanted, hint);
            }
            return std::move(*found);
        });
#else
    return fail("`toolchain.compiler` is \"{}\", which only exists on Windows; use \"clang@<version>\" or "
                "\"system\" here",
                wanted);
#endif
}

} // namespace cx::compilers
