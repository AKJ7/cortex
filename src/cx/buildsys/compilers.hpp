/**
 * @file compilers.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Managed compilers (roadmap 30): `toolchain.compiler`, the pinned releases, and `<cache>/toolchains/`.
 */
#pragma once

// `toolchain.compiler = "clang@22"` names a family and a version prefix. cx uses the
// newest installed release that matches, else downloads the newest pinned one (official
// LLVM release archives, `.tar.xz`, checked against their SHA-256 before unpacking) into
// `<cache>/toolchains/<family>-<version>-<platform>/`. "system" (the default) leaves the
// choice to CC/CXX, `toolchain.cc`/`cxx` and CMake; "msvc" finds Visual Studio with
// `vswhere` and is never downloaded. GCC is a known family without pinned releases yet.
//
// Debug builds of cx read the pinned table from `CX_TEST_COMPILERS` (a TOML file) instead,
// for the end-to-end test; release builds ignore it.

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

    /** Whether this is "system": cx doesn't pick the compiler. */
    [[nodiscard]] bool system() const { return !family; }
    /** Whether cx downloads releases of this family. */
    [[nodiscard]] bool managed() const { return family && *family != Family::Msvc; }
    /** "clang@22", "clang", "msvc" or "system". */
    [[nodiscard]] std::string text() const;
};

/**
 * @brief Parses a `toolchain.compiler` value.
 *
 * @param text "system", "msvc", "clang", "clang@22", "clang@22.1.8", "gcc@14", ...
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
    /** A `provision::host_platform()` name. */
    std::string platform;
    std::string url;
    std::string sha256;
    /** The oldest glibc its Linux binaries run with ("" where that doesn't apply). */
    std::string min_glibc;
};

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
 * @return The choice, or an error naming what is available when nothing matches
 */
Result<Choice> choose(const Spec& spec, const std::vector<Installed>& have, const std::vector<Release>& releases,
                      std::string_view platform);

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
 * @return The release, nullopt with `Fetch::Ignore` when it isn't installed, or an error
 */
Result<std::optional<Installed>> resolve(const Spec& spec, Fetch fetch, std::string_view origin);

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
 * @brief Finds an installed Visual Studio with the C++ tools, for `compiler = "msvc"`.
 *
 * @return The installation directory, or an error that says how to install it (always on
 *         platforms other than Windows)
 */
Result<std::filesystem::path> find_visual_studio();

/**
 * @brief Parses the debug-only override table (`CX_TEST_COMPILERS`).
 *
 * @param text TOML with `[[release]]` tables (`family`, `version`, `platform`, `url`, `sha256`,
 *        optional `min-glibc`; `platform` defaults to the host)
 * @return The releases, or an error for an invalid file
 */
Result<std::vector<Release>> parse_table(std::string_view text);

} // namespace cx::compilers
