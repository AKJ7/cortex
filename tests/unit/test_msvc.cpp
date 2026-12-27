/**
 * @file test_msvc.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for finding MSVC and its environment, with fake installation directories.
 */
#include "test.hpp"

#include "cx/buildsys/msvc.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <vector>

using namespace cx;

namespace {

using std::filesystem::path;

struct TempDir {
    path dir;
    TempDir() {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec) / std::format("cx-test-msvc-{:x}", std::random_device{}());
        (void)fs::create_directories(dir);
    }
    ~TempDir() { (void)fs::remove_all(dir); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// The tools of one MSVC version, for one architecture.
void add_tools(const path& vs, const std::string& version, const std::string& arch = "x64") {
    const auto tools = vs / "VC" / "Tools" / "MSVC" / version;
    (void)fs::write_file(tools / "bin" / ("Host" + arch) / arch / "cl.exe", "");
    (void)fs::create_directories(tools / "include");
    (void)fs::create_directories(tools / "lib" / arch);
}

void add_sdk(const path& kits, const std::string& version, const std::string& arch = "x64") {
    (void)fs::write_file(kits / "Include" / version / "um" / "windows.h", "");
    for (const auto* dir : {"ucrt", "shared"}) {
        (void)fs::create_directories(kits / "Include" / version / dir);
    }
    for (const auto* dir : {"ucrt", "um"}) {
        (void)fs::create_directories(kits / "Lib" / version / dir / arch);
    }
    (void)fs::create_directories(kits / "bin" / version / arch);
}

std::string variable(const msvc::Environment& env, std::string_view name) {
    const auto it = std::ranges::find(env.variables, name, [](const auto& v) { return std::string_view{v.first}; });
    return it == env.variables.end() ? "<unset>" : it->second;
}

std::string native(path p) { return p.make_preferred().string(); }

} // namespace

TEST_CASE("msvc: vswhere's JSON") {
    const auto found = msvc::parse_vswhere(R"([
      {"instanceId": "a", "installationPath": "C:\\VS\\2022", "installationVersion": "17.14.36414.22", "isPrerelease": false},
      {"instanceId": "b", "installationPath": "C:\\VS\\2026", "installationVersion": "18.0.11222.15"},
      {"instanceId": "c", "installationPath": "C:\\VS\\2019", "installationVersion": "16.11.1"},
      {"instanceId": "broken"}
    ])");
    REQUIRE_OK(found);
    REQUIRE(found->has_value());
    CHECK_EQ((*found)->version, std::string{"18.0.11222.15"});
    CHECK_EQ((*found)->dir.string(), std::string{"C:\\VS\\2026"});
    const auto none = msvc::parse_vswhere("[]");
    REQUIRE_OK(none);
    CHECK(!none->has_value());
    CHECK_ERR(msvc::parse_vswhere("{}"));
    CHECK_ERR(msvc::parse_vswhere("Error 0x57: bad parameter"));
}

TEST_CASE("msvc: the environment comes from the installed directories") {
    const TempDir temp;
    const auto vs = temp.dir / "vs";
    const auto kits = temp.dir / "kits" / "10";
    const msvc::Installation installation{.dir = vs, .version = "17.14.36414.22"};

    const auto no_tools = msvc::environment(installation, kits, "x64");
    REQUIRE(!no_tools);
    CHECK(no_tools.error().message().contains("no C++ compiler for x64"));

    add_tools(vs, "14.9.1");
    add_tools(vs, "14.44.35207");
    const auto no_sdk = msvc::environment(installation, kits, "x64");
    REQUIRE(!no_sdk);
    CHECK(no_sdk.error().message().contains("no Windows SDK"));

    add_sdk(kits, "10.0.9999.0"); // older than 26100, though it sorts after it as text
    add_sdk(kits, "10.0.26100.0");
    (void)fs::create_directories(kits / "Include" / "10.0.99999.0"); // left behind by an uninstalled SDK
    (void)fs::create_directories(kits / "Include" / "wdf");
    const auto newest = msvc::environment(installation, kits, "x64");
    REQUIRE_OK(newest);
    CHECK_EQ(newest->tools_version, std::string{"14.44.35207"});
    CHECK_EQ(newest->sdk_version, std::string{"10.0.26100.0"});
    const auto tools = vs / "VC" / "Tools" / "MSVC" / "14.44.35207";
    CHECK_EQ(newest->path_front,
             (std::vector<path>{tools / "bin" / "Hostx64" / "x64", kits / "bin" / "10.0.26100.0" / "x64"}));
    CHECK(newest->path_back.empty());
    // Only directories that exist (no ATL, no C++/WinRT here), in vcvarsall.bat's order.
    const auto include = kits / "Include" / "10.0.26100.0";
    CHECK_EQ(variable(*newest, "INCLUDE"),
             std::format("{};{};{};{}", native(tools / "include"), native(include / "ucrt"), native(include / "um"),
                         native(include / "shared")));
    const auto lib = kits / "Lib" / "10.0.26100.0";
    CHECK_EQ(variable(*newest, "LIB"), std::format("{};{};{}", native(tools / "lib" / "x64"),
                                                   native(lib / "ucrt" / "x64"), native(lib / "um" / "x64")));
    CHECK_EQ(variable(*newest, "VCToolsVersion"), std::string{"14.44.35207"});
    CHECK_EQ(variable(*newest, "WindowsSDKVersion"), std::string{"10.0.26100.0\\"});
    CHECK_EQ(variable(*newest, "VisualStudioVersion"), std::string{"17.0"});

    // The installation's default version wins over a newer one, unless it was removed.
    const auto default_file = vs / "VC" / "Auxiliary" / "Build" / "Microsoft.VCToolsVersion.default.txt";
    (void)fs::write_file(default_file, "14.9.1\r\n");
    const auto chosen = msvc::environment(installation, kits, "x64");
    REQUIRE_OK(chosen);
    CHECK_EQ(chosen->tools_version, std::string{"14.9.1"});
    (void)fs::write_file(default_file, "14.50.1\r\n");
    const auto removed = msvc::environment(installation, kits, "x64");
    REQUIRE_OK(removed);
    CHECK_EQ(removed->tools_version, std::string{"14.44.35207"});

    // The CMake and Ninja that come with Visual Studio go to the end of PATH.
    const auto ninja = vs / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "Ninja";
    (void)fs::create_directories(ninja);
    const auto bundled = msvc::environment(installation, kits, "x64");
    REQUIRE_OK(bundled);
    CHECK_EQ(bundled->path_back, std::vector<path>{ninja});

    // Another architecture needs its own tools and libraries.
    CHECK_ERR(msvc::environment(installation, kits, "arm64"));
    add_tools(vs, "14.44.35207", "arm64");
    add_sdk(kits, "10.0.22621.0", "arm64");
    const auto arm = msvc::environment(installation, kits, "arm64");
    REQUIRE_OK(arm);
    CHECK_EQ(arm->sdk_version, std::string{"10.0.22621.0"});
}

TEST_CASE("msvc: the default compiler on Windows") {
    const auto pick = [](bool cxx, std::vector<std::string> installed) -> std::string {
        const auto found = msvc::default_compiler(cxx, [&](const std::string& name) -> std::optional<path> {
            return std::ranges::contains(installed, name) ? std::optional{path{name}} : std::nullopt;
        });
        return found ? found->string() : "none";
    };
    CHECK_EQ(pick(true, {"clang++", "g++", "clang-cl", "cl"}), std::string{"cl"});
    CHECK_EQ(pick(true, {"clang++", "g++", "clang-cl"}), std::string{"clang-cl"});
    CHECK_EQ(pick(true, {"clang++", "clang", "gcc", "g++"}), std::string{"g++"});
    CHECK_EQ(pick(false, {"clang++", "clang", "gcc", "g++"}), std::string{"gcc"});
    CHECK_EQ(pick(false, {"clang++", "clang"}), std::string{"clang"});
    CHECK_EQ(pick(true, {}), std::string{"none"});
    // GCC has its own headers and libraries; everything else uses MSVC's.
    CHECK(msvc::needs_environment("cl"));
    CHECK(msvc::needs_environment("C:\\LLVM\\bin\\clang-cl.exe"));
    CHECK(msvc::needs_environment("clang++"));
    CHECK(!msvc::needs_environment("G++.exe"));
    CHECK(!msvc::needs_environment("C:/msys64/mingw64/bin/gcc.exe"));
    CHECK(!msvc::needs_environment("x86_64-w64-mingw32-clang++"));
}
