/**
 * @file compilers.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Managed compilers: `toolchain.compiler`, the pinned releases, and `<cache>/toolchains/`.
 */
#pragma once

// `toolchain.compiler = "clang@22"` names a family and a version prefix. cx uses the
// newest installed release that matches, else downloads the newest pinned one (official
// LLVM release archives, `.tar.xz`, checked against their SHA-256 before unpacking) into
// `<cache>/toolchains/<family>-<version>-<platform>/`. "system" (the default) leaves the
// choice to CC/CXX, `toolchain.cc`/`cxx` and CMake (on Windows: MSVC when it is installed);
// "msvc" finds Visual Studio with `vswhere` and is never downloaded. "clang-cl@22" is the same
// release as "clang@22", used through its MSVC-compatible driver.
//
// GCC publishes no binaries, so its releases are archives the cx project builds itself:
// native compilers, cross compilers for a target triple (`<family>-<version>-<target>-<platform>/`,
// programs named `bin/<target>-gcc`) and musl sysroots for Clang (`sysroot-<target>-<version>-any/`).
// Besides the pinned SHA-256, each of them must carry a signature by one of kToolchainKeys,
// checked before unpacking. `toolchains/` builds them, and `toolchain_pins.hpp` lists them; while
// that list is empty, `gcc@N` says so.
//
// Debug builds of cx read the pinned table (and the keys) from `CX_TEST_COMPILERS` (a TOML
// file) instead, for the end-to-end test; release builds ignore it.

#include "cx/buildsys/msvc.hpp"
#include "cx/formats/signing.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::compilers {

/**
 * @brief The compiler families `toolchain.compiler` can name.
 */
enum class Family { Clang, Gcc, Msvc };

/**
 * @brief The family's name as written in `toolchain.compiler` ("clang", "gcc", "msvc").
 *
 * @param family The family
 * @return Its name
 */
std::string_view name(Family family);

/**
 * @brief A parsed `toolchain.compiler`.
 */
struct Spec {
    /** The family, or nullopt for "system". */
    std::optional<Family> family;
    /** A version prefix: "" (any), "22", "22.1" or "22.1.8". */
    std::string version;
    /** "clang-cl": Clang's MSVC-compatible driver, with MSVC's libraries (Windows only). */
    bool clang_cl = false;

    /** Whether this is "system": cx doesn't pick the compiler. */
    [[nodiscard]] bool system() const { return !family; }
    /** Whether cx downloads releases of this family. */
    [[nodiscard]] bool managed() const { return family && *family != Family::Msvc; }
    /** "clang@22", "clang", "clang-cl@22", "msvc" or "system". */
    [[nodiscard]] std::string text() const;
};

/**
 * @brief Parses a `toolchain.compiler` value.
 *
 * @param text "system", "msvc", "clang", "clang@22", "clang@22.1.8", "clang-cl@22", "gcc@14", ...
 * @return The spec, or an error that says what is accepted
 */
Result<Spec> parse_spec(std::string_view text);

/**
 * @brief Whether `version` is matched by a version prefix, component by component.
 *
 * @param prefix "" (anything), "22", "22.1" or "22.1.8"
 * @param version A full version such as "22.1.8"
 * @return True if every component of `prefix` equals the one of `version`
 */
bool matches(std::string_view prefix, std::string_view version);

/**
 * @brief Compares dotted versions numerically.
 *
 * @param a A version such as "22.1.8"
 * @param b Another version
 * @return True if `a` is older than `b`
 */
bool older(std::string_view a, std::string_view b);

/**
 * @brief A release cx can download.
 */
struct Release {
    Family family = Family::Clang;
    std::string version;
    /** A `provision::host_platform()` name ("any" for a sysroot). */
    std::string platform;
    std::string url;
    std::string sha256;
    /** The oldest glibc its Linux binaries run with ("" where that doesn't apply). */
    std::string min_glibc;
    /** The triple a cross compiler or sysroot is for ("" for a native compiler). */
    std::string target = {};
    /** A sysroot (a target's C library and headers), not a compiler. */
    bool sysroot = false;
    /** The `.sig` text of toolchain_statement(), for releases cx builds itself. */
    std::string signature = {};
};

/**
 * @brief Whether a release must be signed: one the cx project builds (GCC, sysroots), not an upstream one.
 *
 * @param release The release
 * @return True for GCC releases and sysroots
 */
bool needs_signature(const Release& release);

/**
 * @brief The text a toolchain release's signature signs: what it is, and its checksum.
 *
 * @param release The release
 * @return `cx-toolchain` lines with the family (or `sysroot`), version, platform, target and SHA-256
 */
std::string toolchain_statement(const Release& release);

/**
 * @brief The keys toolchain signatures are checked against.
 *
 * @return kToolchainKeys, or in debug builds the `keys` of the `CX_TEST_COMPILERS` table when it is set
 */
Result<std::vector<signing::PublicKey>> toolchain_keys();

/**
 * @brief A Linux target triple cx has managed toolchains for.
 */
struct ManagedTarget {
    std::string triple;
    /** CMake's `CMAKE_SYSTEM_PROCESSOR`. */
    std::string processor;
    /** A musl target: programs link statically by default. */
    bool musl = false;
};

/**
 * @brief The managed target a triple names, if cx knows it.
 *
 * `x86_64-linux-musl`, `aarch64-linux-musl`, `x86_64-linux-gnu`, `aarch64-linux-gnu`,
 * `armv7-linux-gnueabihf` and `riscv64-linux-gnu`.
 *
 * @param triple A target triple
 * @return The target, or nullopt
 */
std::optional<ManagedTarget> managed_target(std::string_view triple);

/**
 * @brief The pinned releases, for every platform.
 *
 * @return The built-in table, or in debug builds the one `CX_TEST_COMPILERS` names
 */
Result<std::vector<Release>> pinned();

/**
 * @brief A release unpacked in `<cache>/toolchains/`.
 */
struct Installed {
    Family family = Family::Clang;
    std::string version;
    std::filesystem::path dir;
    /** The triple of a cross compiler or sysroot ("" for a native compiler). */
    std::string target = {};
    bool sysroot = false;
};

/**
 * @brief Where releases are unpacked: `<cache>/toolchains`.
 *
 * @return The directory (which may not exist), or an error if there is no cache directory
 */
Result<std::filesystem::path> toolchains_dir();

/**
 * @brief The releases installed for this platform, newest first per family.
 *
 * @return The installed releases (none if the directory doesn't exist)
 */
Result<std::vector<Installed>> installed();

/**
 * @brief What a spec resolves to: an installed release, or one to download.
 */
struct Choice {
    std::optional<Installed> installed;
    std::optional<Release> download;
};

/**
 * @brief Picks the newest installed release matching `spec`, else the newest pinned one for `platform`.
 *
 * @param spec A managed spec
 * @param have The installed releases
 * @param releases The pinned releases (of every platform)
 * @param platform The platform to download for
 * @param target The triple of a cross compiler, or "" for a native one
 * @return The choice, or an error naming what is available when nothing matches
 */
Result<Choice> choose(const Spec& spec, const std::vector<Installed>& have, const std::vector<Release>& releases,
                      std::string_view platform, std::string_view target = "");

/**
 * @brief Picks the newest installed sysroot for a target, else the newest pinned one.
 *
 * @param target The triple, e.g. `x86_64-linux-musl`
 * @param have The installed releases
 * @param releases The pinned releases
 * @return The choice, or an error when cx has no sysroot for it
 */
Result<Choice> choose_sysroot(std::string_view target, const std::vector<Installed>& have,
                              const std::vector<Release>& releases);

/**
 * @brief How `resolve` may get a release that isn't installed.
 */
enum class Fetch {
    /** Download it. */
    Download,
    /** Fail with a message that says how to install it (`--locked`). */
    CachedOnly,
    /** Return nothing, even when no release could be downloaded (`cx metadata`, `cx tools list`). */
    Ignore,
};

/**
 * @brief The installed release for `spec`, downloading it if `fetch` allows.
 *
 * @param spec A managed spec
 * @param fetch Whether a missing release may be downloaded
 * @param origin Where the spec comes from, for messages (e.g. "`toolchain.compiler` in cx.toml")
 * @param target The triple of a cross compiler, or "" for a native one
 * @return The release, nullopt with `Fetch::Ignore` when it isn't installed, or an error
 */
Result<std::optional<Installed>> resolve(const Spec& spec, Fetch fetch, std::string_view origin,
                                         std::string_view target = "");

/**
 * @brief The newest cross GCC cx has for a target, whatever its version, for the bare-metal presets.
 *
 * @param target The triple its programs carry, e.g. `arm-none-eabi`
 * @param fetch Whether a missing one may be downloaded
 * @return The compiler; nullopt when cx has none for it (or, without downloading, none installed)
 */
Result<std::optional<Installed>> resolve_cross(std::string_view target, Fetch fetch);

/**
 * @brief The installed sysroot for a target, downloading it if `fetch` allows.
 *
 * @param target The triple, e.g. `x86_64-linux-musl`
 * @param fetch Whether a missing sysroot may be downloaded
 * @param origin What needs it, for messages
 * @return The sysroot, nullopt with `Fetch::Ignore` when it isn't installed, or an error
 */
Result<std::optional<Installed>> resolve_sysroot(std::string_view target, Fetch fetch, std::string_view origin);

/**
 * @brief What `install` did: the release, and whether it was downloaded now.
 */
struct InstallResult {
    Installed installed;
    bool fresh = false;
};

/**
 * @brief Downloads, checks and unpacks a release unless it is installed already.
 *
 * @param release The release
 * @return The installed release, or an error (offline, a checksum mismatch, a C library
 *         that is too old, a compiler that doesn't run)
 */
Result<InstallResult> install(const Release& release);

/**
 * @brief A program of an installed release, e.g. `bin/clang++`, with `.exe` on Windows.
 *
 * A cross compiler's programs carry its target: `bin/aarch64-linux-gnu-gcc`.
 *
 * @param release The installed release
 * @param program "clang", "clang++", "gcc", "g++", "clang-format", "clang-tidy"
 * @return The path, whether or not it exists
 */
std::filesystem::path program(const Installed& release, std::string_view program);

/**
 * @brief The C compiler of an installed release.
 *
 * @param release The installed release
 * @return The C compiler (`clang`, `gcc`)
 */
std::filesystem::path c_compiler(const Installed& release);
/**
 * @brief The C++ compiler of an installed release.
 *
 * @param release The installed release
 * @return The C++ compiler (`clang++`, `g++`)
 */
std::filesystem::path cxx_compiler(const Installed& release);

/**
 * @brief A MinGW-w64 target triple, for `--target` with a cross compiler from `PATH`.
 *
 * @param triple A target triple
 * @return CMake's `CMAKE_SYSTEM_PROCESSOR` for `x86_64-`, `i686-` and `aarch64-w64-mingw32`, else nullopt
 */
std::optional<std::string> mingw_processor(std::string_view triple);

/**
 * @brief Finds an installed Visual Studio with the C++ tools, for `compiler = "msvc"`.
 *
 * @param wanted The `toolchain.compiler` value that needs it, for messages
 * @return The installation, or an error that says how to install it (always on
 *         platforms other than Windows)
 */
Result<msvc::Installation> find_visual_studio(std::string_view wanted = "msvc");

/**
 * @brief Parses the debug-only override table (`CX_TEST_COMPILERS`).
 *
 * @param text TOML with `[[release]]` tables (`family`, `version`, `platform`, `url`, `sha256`,
 *        optional `min-glibc`, `target`, `signature`, and `kind = "sysroot"`; `platform` defaults
 *        to the host, "any" for sysroots), and an optional top-level `keys` list
 * @return The releases, or an error for an invalid file
 */
Result<std::vector<Release>> parse_table(std::string_view text);

} // namespace cx::compilers
