/**
 * @file msvc.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Works out MSVC's build environment from the installed directories.
 */
#include "cx/buildsys/msvc.hpp"

#include "cx/buildsys/compilers.hpp"
#include "cx/formats/json.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <format>
#include <system_error>

namespace cx::msvc {
namespace {

using std::filesystem::path;

/// Dotted digits, as the version directories are named ("14.44.35207"), not "wdf" or "v170".
bool is_version(std::string_view text) {
    return !text.empty() && text.front() != '.' && text.back() != '.' &&
           std::ranges::all_of(text, [](char c) { return c == '.' || (c >= '0' && c <= '9'); });
}

/// The version directories in `dir`, newest first.
std::vector<std::string> versions_in(const path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it{dir, ec}; !ec && it != std::filesystem::directory_iterator{};
         it.increment(ec)) {
        auto name = it->path().filename().string();
        if (is_version(name) && fs::is_directory(it->path())) {
            out.push_back(std::move(name));
        }
    }
    std::ranges::sort(out, [](const std::string& a, const std::string& b) { return compilers::older(b, a); });
    return out;
}

/// A `;`-separated list of the directories that exist.
std::string existing(const std::vector<path>& dirs) {
    std::string out;
    for (const auto& dir : dirs) {
        if (fs::is_directory(dir)) {
            out += (out.empty() ? "" : ";") + path{dir}.make_preferred().string();
        }
    }
    return out;
}

/// `dir` with a trailing separator, as vcvarsall.bat writes these variables.
std::string with_separator(path dir) {
    dir.make_preferred();
    return dir.string() + static_cast<char>(path::preferred_separator);
}

} // namespace

Result<std::optional<Installation>> parse_vswhere(std::string_view json) {
    auto doc = json::parse(json);
    if (!doc) {
        return fail("could not read the output of `vswhere`: {}", doc.error().message());
    }
    const auto* list = doc->as_array();
    if (list == nullptr) {
        return fail("could not read the output of `vswhere`: it is not a list");
    }
    std::optional<Installation> newest;
    for (const auto& entry : *list) {
        const auto* dir = entry.find("installationPath");
        const auto* version = entry.find("installationVersion");
        if (dir == nullptr || dir->as_string() == nullptr || version == nullptr || version->as_string() == nullptr ||
            !is_version(*version->as_string())) {
            continue;
        }
        if (!newest || compilers::older(newest->version, *version->as_string())) {
            newest = Installation{.dir = path{*dir->as_string()}, .version = *version->as_string()};
        }
    }
    return newest;
}

Result<Environment> environment(const Installation& installation, const path& windows_kits, std::string_view arch) {
    const auto vc = installation.dir / "VC";
    Environment out;
    const auto has_compiler = [&](const std::string& version) {
        return fs::is_regular_file(vc / "Tools" / "MSVC" / version / "bin" / std::format("Host{}", arch) / arch /
                                   "cl.exe");
    };
    // The version a Developer Prompt uses; it may name one that has been removed since.
    if (auto text = fs::read_file(vc / "Auxiliary" / "Build" / "Microsoft.VCToolsVersion.default.txt")) {
        auto version = *text;
        while (!version.empty() && std::isspace(static_cast<unsigned char>(version.back())) != 0) {
            version.pop_back();
        }
        if (is_version(version) && has_compiler(version)) {
            out.tools_version = version;
        }
    }
    if (out.tools_version.empty()) {
        const auto versions = versions_in(vc / "Tools" / "MSVC");
        const auto found = std::ranges::find_if(versions, has_compiler);
        if (found == versions.end()) {
            return fail(
                "the Visual Studio in `{}` has no C++ compiler for {} (`cl.exe`); add the \"Desktop development "
                "with C++\" workload in the Visual Studio Installer",
                installation.dir.string(), arch);
        }
        out.tools_version = *found;
    }
    for (const auto& version : versions_in(windows_kits / "Include")) {
        // An SDK that was only partly removed keeps its directory.
        if (fs::is_regular_file(windows_kits / "Include" / version / "um" / "windows.h") &&
            fs::is_directory(windows_kits / "Lib" / version / "ucrt" / arch) &&
            fs::is_directory(windows_kits / "Lib" / version / "um" / arch)) {
            out.sdk_version = version;
            break;
        }
    }
    if (out.sdk_version.empty()) {
        return fail("there is no Windows SDK for {} in `{}`; add one in the Visual Studio Installer (it is part of the "
                    "\"Desktop development with C++\" workload)",
                    arch, windows_kits.string());
    }

    const auto tools = vc / "Tools" / "MSVC" / out.tools_version;
    const auto sdk_include = windows_kits / "Include" / out.sdk_version;
    const auto sdk_lib = windows_kits / "Lib" / out.sdk_version;
    out.path_front = {tools / "bin" / std::format("Host{}", arch) / arch, windows_kits / "bin" / out.sdk_version / arch,
                      windows_kits / "bin" / arch};
    const auto bundled = installation.dir / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake";
    out.path_back = {bundled / "CMake" / "bin", bundled / "Ninja"};
    for (auto* dirs : {&out.path_front, &out.path_back}) {
        std::erase_if(*dirs, [](const path& dir) { return !fs::is_directory(dir); });
    }
    out.variables = {
        {"INCLUDE", existing({tools / "include", tools / "atlmfc" / "include", vc / "Auxiliary" / "VS" / "include",
                              sdk_include / "ucrt", sdk_include / "um", sdk_include / "shared", sdk_include / "winrt",
                              sdk_include / "cppwinrt"})},
        {"LIB", existing({tools / "lib" / arch, tools / "atlmfc" / "lib" / arch, sdk_lib / "ucrt" / arch,
                          sdk_lib / "um" / arch})},
        {"LIBPATH",
         existing({tools / "lib" / arch, tools / "atlmfc" / "lib" / arch,
                   windows_kits / "UnionMetadata" / out.sdk_version, windows_kits / "References" / out.sdk_version})},
        {"VSINSTALLDIR", with_separator(installation.dir)},
        {"VCINSTALLDIR", with_separator(vc)},
        {"VCToolsInstallDir", with_separator(tools)},
        {"VCToolsVersion", out.tools_version},
        {"WindowsSdkDir", with_separator(windows_kits)},
        {"WindowsSDKVersion", out.sdk_version + "\\"},
        {"UniversalCRTSdkDir", with_separator(windows_kits)},
        {"UCRTVersion", out.sdk_version},
        {"VSCMD_ARG_HOST_ARCH", std::string{arch}},
        {"VSCMD_ARG_TGT_ARCH", std::string{arch}},
        {"VisualStudioVersion", installation.version.substr(0, installation.version.find('.')) + ".0"},
    };
    return out;
}

std::optional<path> default_compiler(bool cxx, const std::function<std::optional<path>(const std::string&)>& find) {
    for (const std::string name : {"cl", "clang-cl", cxx ? "g++" : "gcc", cxx ? "clang++" : "clang"}) {
        if (auto found = find(name)) {
            return found;
        }
    }
    return std::nullopt;
}

bool needs_environment(std::string_view program) {
    // Both separators, on every platform.
    auto stem = std::string{program.substr(program.find_last_of("/\\") + 1)};
    std::ranges::transform(stem, stem.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (stem.find("mingw") != std::string::npos) {
        return false;
    }
    // ("clang++" contains "g++".)
    return stem.find("clang") != std::string::npos ||
           (stem.find("g++") == std::string::npos && stem.find("gcc") == std::string::npos);
}

Result<void> load([[maybe_unused]] std::string_view wanted) {
#ifdef _WIN32
    static bool loaded = false;
    const auto set = [](const char* name) {
        const char* value = std::getenv(name);
        return value != nullptr && *value != '\0';
    };
    if (loaded || set("VCINSTALLDIR") || (set("INCLUDE") && process::find_program("cl"))) {
        return {};
    }
#if defined(_M_ARM64)
    constexpr std::string_view kArch = "arm64";
#else
    constexpr std::string_view kArch = "x64";
#endif
    return compilers::find_visual_studio(wanted)
        .and_then([&](const Installation& installation) {
            const char* program_files = std::getenv("ProgramFiles(x86)");
            const path kits =
                path{program_files != nullptr ? program_files : "C:\\Program Files (x86)"} / "Windows Kits" / "10";
            return environment(installation, kits, kArch);
        })
        .and_then([](const Environment& env) -> Result<void> {
            std::string value;
            const auto add = [&](const std::string& dir) {
                if (!dir.empty()) {
                    value += (value.empty() ? "" : ";") + dir;
                }
            };
            for (const auto& dir : env.path_front) {
                add(dir.string());
            }
            const char* current = std::getenv("PATH");
            add(current != nullptr ? current : "");
            for (const auto& dir : env.path_back) {
                add(dir.string());
            }
            for (const auto& [name, text] : env.variables) {
                if (auto r = process::set_environment(name, text); !r) {
                    return r;
                }
            }
            loaded = true;
            return process::set_environment("PATH", value);
        });
#else
    return {};
#endif
}

} // namespace cx::msvc
