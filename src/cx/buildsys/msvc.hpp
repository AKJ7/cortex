/**
 * @file msvc.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief MSVC's build environment (`PATH`, `INCLUDE`, `LIB`, ...) without a Developer Prompt.
 *
 * cx reads Visual Studio's and the Windows SDK's directories and works out what
 * `vcvarsall.bat` would set, instead of running it: that needs a shell and takes seconds.
 * Everything except load() only looks at directories, so it is tested on every platform.
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::msvc {

/** @brief An installed Visual Studio (or its Build Tools). */
struct Installation {
    std::filesystem::path dir;
    /** `installationVersion`, e.g. "17.14.36414.22". */
    std::string version;
};

/**
 * @brief Reads the output of `vswhere -format json -utf8`.
 *
 * @param json The output: a list of installations
 * @return The newest installation, nullopt when the list is empty, or an error for other text
 */
Result<std::optional<Installation>> parse_vswhere(std::string_view json);

/** @brief The variables a build with MSVC needs. */
struct Environment {
    /** The directories to put in front of `PATH` (`cl.exe`, the SDK's `rc.exe` and `mt.exe`). */
    std::vector<std::filesystem::path> path_front;
    /** The directories to put at its end: the CMake and Ninja that come with Visual Studio. */
    std::vector<std::filesystem::path> path_back;
    /** Every other variable, as (name, value) pairs. */
    std::vector<std::pair<std::string, std::string>> variables;
    /** The MSVC tools' version, e.g. "14.44.35207". */
    std::string tools_version;
    /** The Windows SDK's version, e.g. "10.0.26100.0". */
    std::string sdk_version;
};

/**
 * @brief Works out the environment for building for the machine's own architecture.
 *
 * The tools are the installation's default version (`Microsoft.VCToolsVersion.default.txt`), else
 * the newest one; the SDK is the newest complete Windows 10/11 SDK.
 *
 * @param installation The Visual Studio installation
 * @param windows_kits The SDKs' directory, `<Program Files (x86)>\Windows Kits\10`
 * @param arch "x64" or "arm64"
 * @return The environment, or an error that says what is missing
 */
Result<Environment> environment(const Installation& installation, const std::filesystem::path& windows_kits,
                                std::string_view arch);

/**
 * @brief The compiler `toolchain.compiler = "system"` means on Windows.
 *
 * MSVC (`cl`), else clang-cl, else MinGW's GCC, else Clang.
 *
 * @param cxx Whether to look for the C++ compiler (`g++`) or the C one (`gcc`)
 * @param find Looks up a program
 * @return The first compiler found, or nullopt
 */
std::optional<std::filesystem::path>
default_compiler(bool cxx, const std::function<std::optional<std::filesystem::path>(const std::string&)>& find);

/**
 * @brief Whether a compiler builds against MSVC's headers and libraries, so it needs the environment.
 *
 * @param program A compiler's name or path
 * @return False for GCC (`g++`, `x86_64-w64-mingw32-gcc`), true for anything else
 */
bool needs_environment(std::string_view program);

/**
 * @brief Puts MSVC's environment into this process's, for the build tools cx starts.
 *
 * Does nothing in a Developer Prompt (`VCINSTALLDIR`, or `INCLUDE` with `cl` in `PATH`), after an
 * earlier call that succeeded, and on platforms other than Windows.
 *
 * @param wanted The `toolchain.compiler` that needs it, for messages
 * @return Nothing, or an error when no complete Visual Studio is installed
 */
Result<void> load(std::string_view wanted);

} // namespace cx::msvc
