/**
 * @file provision.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The external tools cx runs: settings, pinned releases, PATH lookup and downloads.
 */
#pragma once

// The external programs cx runs: CMake (and its ctest), Ninja, clang-format,
// clang-tidy and Doxygen, plus the build systems of foreign dependencies (roadmap 43): Python and
// SCons, vcpkg, make and autoreconf. CMake, Ninja, the LLVM tools, Doxygen, Python and
// SCons are found in PATH or downloaded (Doxygen only for Linux x86-64, macOS and Windows x64): cx pins one release of each (URL and SHA-256 per
// platform) and unpacks it into `<cache>/tools/`, so a machine needs no CMake, LLVM or
// Python installation to use cx. vcpkg, make and autoreconf have no downloads.
//
// `tools.<name>` in config.toml (or `CX_<NAME>`) chooses:
//   "auto"     (default) the program in PATH; if there is none (or, for CMake, it is
//              older than kMinCMake), the pinned release. On Windows, Ninja is never
//              downloaded automatically: without it CMake uses Visual Studio, which
//              finds MSVC without a developer prompt.
//              Python must be 3.7 or newer. vcpkg is `$VCPKG_ROOT/vcpkg` before PATH.
//   "system"   only the program in PATH. For Ninja, none means CMake's default generator.
//   "managed"  always the pinned release.
//   a path, or a program name looked up in PATH.

#include "cx/support/error.hpp"

#include <array>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cx::provision {

enum class Tool {
    CMake,
    Ninja,
    ClangFormat,
    ClangTidy,
    Doxygen,
    Python,
    SCons,
    Vcpkg,
    Make,
    Autoreconf,
    /** Coverage tools (roadmap 35): found next to the compiler or in PATH, never downloaded. */
    LlvmProfdata,
    LlvmCov,
    Gcov,
    /** pkg-config or pkgconf (roadmap 46): found only, never downloaded. */
    PkgConfig,
    /** Debuggers for `cx debug` (roadmap 66): found only, never downloaded. */
    Gdb,
    Lldb,
    Devenv,
    /** Conan 2 and xmake (its `xrepo`) for `conan`/`xmake` dependencies (roadmap 70): pinned downloads. */
    Conan,
    Xmake,
};
inline constexpr std::array kTools{Tool::CMake,     Tool::Ninja, Tool::ClangFormat,  Tool::ClangTidy, Tool::Doxygen,
                                   Tool::Python,    Tool::SCons, Tool::Vcpkg,        Tool::Make,      Tool::Autoreconf,
                                   Tool::LlvmProfdata, Tool::LlvmCov, Tool::Gcov,    Tool::PkgConfig, Tool::Gdb,
                                   Tool::Lldb,      Tool::Devenv, Tool::Conan,       Tool::Xmake};
/// What `cx tools install` without a name downloads: the tools of `cx build`, `fmt`,
/// `lint` and `doc`. Python and SCons are only downloaded for SCons dependencies, or
/// when named.
inline constexpr std::array kDefaultInstall{Tool::CMake, Tool::Ninja, Tool::ClangFormat, Tool::ClangTidy,
                                            Tool::Doxygen};

/// "cmake", "ninja", "clang-format", "clang-tidy", "doxygen", "python", "scons", "vcpkg",
/// "make", "autoreconf", "llvm-profdata", "llvm-cov", "gcov", "pkg-config", "gdb", "lldb", "devenv",
/// "conan", "xmake": the program, the `tools.<name>` key and the
/// argument of `cx tools install`.
std::string_view name(Tool tool);
std::optional<Tool> from_name(std::string_view name);
/// The release cx downloads, e.g. "4.5.1" for CMake; "" for the tools without downloads.
std::string_view pinned_version(Tool tool);

/// The generated CMakeLists.txt needs at least this CMake.
inline constexpr std::string_view kMinCMake = "3.25";
/// SCons 4 needs at least this Python.
inline constexpr std::string_view kMinPython = "3.7";
/** cx runs Conan 2's commands (`conan profile detect --name`, lockfiles, `CONAN_HOME`); Conan 1 has none of them. */
inline constexpr std::string_view kMinConan = "2.0";

/// "linux-x86_64", "linux-aarch64", "macos-x86_64", "macos-aarch64", "windows-x86_64",
/// "windows-aarch64", or nullopt for platforms cx has no downloads for.
std::optional<std::string_view> host_platform();
/// Whether cx can download `tool` for this platform.
bool downloadable(Tool tool);

/// The `tools.<name>` setting and where it comes from.
struct Setting {
    std::string value;  // "auto", "system", "managed", or a program
    std::string origin; // "default", "environment variable `CX_CMAKE`", "user config `...`"
};
Setting setting(Tool tool);

enum class Source { System, Managed, Configured };

struct Located {
    std::filesystem::path program;
    std::string version; // "" if unknown (only CMake's is checked when it is found)
    Source source = Source::System;
};

/// What locate() would use, without downloading anything.
struct Choice {
    Setting setting;
    std::optional<Located> found; // a program to use
    bool download = false;        // the pinned release, which is not downloaded yet
    std::string reason;           // why the program in PATH is not used (for messages)
};
Result<Choice> choose(Tool tool);

/// The program to run, downloading the pinned release if the setting calls for it.
/// nullopt only for Ninja: use CMake's default generator. Results are kept for the run.
Result<std::optional<Located>> locate(Tool tool);
/**
 * @brief Makes "auto" use `program` for `tool` instead of looking in PATH, for this run.
 *
 * `cx fmt` and `cx lint` pass the clang-format and clang-tidy of the project's managed
 * compiler (roadmap 30), so formatting and linting match the compiler.
 *
 * @param tool The tool
 * @param program The program to use while `tools.<name>` is "auto"
 */
void prefer(Tool tool, Located program);

/// locate() for the tools that are always needed (all but Ninja).
Result<Located> require(Tool tool);

/// The `ctest` next to a `cmake`; "ctest" in PATH if there is none.
std::filesystem::path ctest(const Located& cmake);

/// Downloads and unpacks the pinned release unless it is already there. `fresh` tells
/// whether it was downloaded now.
struct Installed {
    Located tool;
    bool fresh = false;
};
Result<Installed> install(Tool tool);

/// Where pinned releases are unpacked: `<cache>/tools`.
Result<std::filesystem::path> tools_dir();

/// The names of the directories in tools_dir() that hold the releases cx pins for
/// this platform (other ones are superseded, for `cx cache gc`).
std::set<std::string> pinned_tool_dirs();

/// Runs `<program> --version` and returns the first version number it prints.
std::optional<std::string> probe_version(const std::filesystem::path& program);
/// The command that runs SCons: the `scons` program, or for the managed release
/// `<python> <wheel dir>/cx-scons.py`. Locates (and may download) Python and SCons.
Result<std::vector<std::string>> scons_command();

/// The first version number in `--version` output: "cmake version 3.28.3" -> "3.28.3".
std::optional<std::string> parse_version(std::string_view output);
/// Whether a dotted version ("3.28.3", "4.0") is at least `minimum` ("3.25").
bool at_least(std::string_view version, std::string_view minimum);

/// Where a pinned file is downloaded from: `url` itself, or with `tools.mirror` /
/// `CX_TOOLS_MIRROR` set, `<mirror>/<tool>/<version>/<file name>`.
std::string download_url(std::string_view url, Tool tool, std::string_view mirror);

} // namespace cx::provision
