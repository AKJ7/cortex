/**
 * @file test_self_update.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of `cx self update`: `cx-release.toml`, release URLs and package manager installs.
 */
#include "test.hpp"

#include "cx/commands/self_update.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <system_error>

using namespace cx;

namespace {

const std::string kSum(64, 'a');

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

std::string asset(std::string_view platform, std::string_view file, std::string_view sha256) {
    return std::format("\n[[asset]]\nplatform = \"{}\"\nfile = \"{}\"\nsha256 = \"{}\"\n", platform, file, sha256);
}

} // namespace

TEST_CASE("self update: parse cx-release.toml") {
    const auto text = "version = \"0.0.5\"\n" + asset("macos-aarch64", "cx-0.0.5-macos-aarch64.tar.gz", kSum) +
                      asset("linux-x86_64", "cx-0.0.5-linux-x86_64.tar.gz", kSum);
    auto release = self_update::parse_release(text);
    REQUIRE_OK(release);
    CHECK_EQ(release->version.to_string(), std::string{"0.0.5"});
    REQUIRE(release->assets.size() == 2);
    // Sorted by platform, so format_release is deterministic.
    CHECK_EQ(release->assets[0].platform, std::string{"linux-x86_64"});
    const auto* mac = self_update::find_asset(*release, "macos-aarch64");
    REQUIRE(mac != nullptr);
    CHECK_EQ(mac->file, std::string{"cx-0.0.5-macos-aarch64.tar.gz"});
    CHECK(self_update::find_asset(*release, "windows-x86_64") == nullptr);

    // format_release writes what parse_release reads.
    auto again = self_update::parse_release(self_update::format_release(*release));
    REQUIRE_OK(again);
    CHECK_EQ(self_update::format_release(*again), self_update::format_release(*release));
}

TEST_CASE("self update: invalid cx-release.toml") {
    CHECK_ERR(self_update::parse_release("[[asset]]\n"));                      // no version
    CHECK_ERR(self_update::parse_release("version = \"0.5\"\n"));              // not semver
    CHECK_ERR(self_update::parse_release("version = \"0.0.5\"\nasset = 1\n")); // not [[asset]]
    const std::string v = "version = \"0.0.5\"\n";
    CHECK_ERR(self_update::parse_release(v + "\n[[asset]]\nplatform = \"linux-x86_64\"\nfile = \"a.tar.gz\"\n"));
    CHECK_ERR(self_update::parse_release(v + asset("linux-x86_64", "a.tar.gz", "abc")));
    CHECK_ERR(self_update::parse_release(v + asset("linux-x86_64", "a.tar.gz", std::string(64, 'A'))));
    CHECK_ERR(self_update::parse_release(v + asset("linux-x86_64", "../a.tar.gz", kSum)));
    CHECK_ERR(self_update::parse_release(v + asset("linux-x86_64", "dir\\a.zip", kSum)));
    CHECK_ERR(self_update::parse_release(v + asset("linux-x86_64", "a.tar.gz", kSum) +
                                         asset("linux-x86_64", "b.tar.gz", kSum)));
    CHECK_OK(self_update::parse_release(v)); // a release may have no builds at all
}

TEST_CASE("self update: release file URLs follow GitHub's layout") {
    const auto base = std::string{"https://github.com/o/r/releases/"};
    CHECK_EQ(self_update::release_file_url(base, std::nullopt, "cx-release.toml"),
             std::string{"https://github.com/o/r/releases/latest/download/cx-release.toml"});
    auto version = Version::parse("1.2.3-rc.1");
    REQUIRE_OK(version);
    CHECK_EQ(self_update::release_file_url(base, *version, "cx.zip"),
             std::string{"https://github.com/o/r/releases/download/v1.2.3-rc.1/cx.zip"});
    CHECK_EQ(self_update::release_file_url("/tmp/mirror", std::nullopt, "x"),
             std::string{"/tmp/mirror/latest/download/x"});
}

TEST_CASE("self update: package manager installs are left alone") {
    CHECK(self_update::managed_elsewhere("/opt/homebrew/bin/cx").has_value());
    CHECK(self_update::managed_elsewhere("/usr/local/Cellar/cx/0.0.4/bin/cx").has_value());
    CHECK(self_update::managed_elsewhere("/nix/store/abc-cx-0.0.4/bin/cx").has_value());
    CHECK(self_update::managed_elsewhere("/usr/bin/cx").has_value());
    CHECK(!self_update::managed_elsewhere("/home/me/.local/bin/cx").has_value());
    CHECK(!self_update::managed_elsewhere("/usr/local/bin/cx").has_value());
}

TEST_CASE("self update: every install channel is recognized") {
    const auto channel = [](const char* program) { return self_update::managed_elsewhere(program).value_or("(none)"); };
    CHECK_EQ(channel("C:/Users/me/scoop/apps/cx/1.5.0/cx.exe"), std::string{"Scoop (`scoop update cx`)"});
    CHECK_EQ(channel("C:/Users/me/AppData/Local/Microsoft/WinGet/Packages/AKJ7.cx_Microsoft.Winget.Source_8w/"
                     "cx-1.5.0-windows-x86_64/cx.exe"),
             std::string{"winget (`winget upgrade AKJ7.cx`)"});
    CHECK_EQ(channel("/home/me/.local/share/pipx/venvs/cx-bin/bin/cx"), std::string{"pipx (`pipx upgrade cx-bin`)"});
    CHECK_EQ(channel("/home/me/.local/share/uv/tools/cx-bin/bin/cx"), std::string{"uv (`uv tool upgrade cx-bin`)"});
    CHECK_EQ(channel("/home/linuxbrew/.linuxbrew/Cellar/cx/1.5.0/bin/cx"), std::string{"Homebrew (`brew upgrade cx`)"});
}

TEST_CASE("self update: a channel's marker file names it") {
    TempDir dir;
    const auto program = dir.path / "prefix" / "bin" / "cx";
    REQUIRE_OK(fs::create_directories(program.parent_path()));
    REQUIRE_OK(fs::write_file(program, "#!/bin/sh\n"));
    CHECK(!self_update::managed_elsewhere(program).has_value());

    // The wheel, the AUR package, the Homebrew formula and the Nix package write share/cx/install-channel.
    const auto marker = program.parent_path() / self_update::kChannelMarker;
    REQUIRE_OK(fs::create_directories(marker.parent_path()));
    REQUIRE_OK(fs::write_file(marker, "PyPI (`uv tool upgrade cx-bin` or `pip install --upgrade cx-bin`)\r\nmore\n"));
    CHECK_EQ(self_update::managed_elsewhere(program).value_or(""),
             std::string{"PyPI (`uv tool upgrade cx-bin` or `pip install --upgrade cx-bin`)"});
    REQUIRE_OK(fs::write_file(marker, "\n"));
    CHECK_EQ(self_update::managed_elsewhere(program).value_or(""), std::string{"a package manager"});
    REQUIRE_OK(fs::remove_all(marker.parent_path()));

    // pip into a virtual environment, without a marker.
    REQUIRE_OK(fs::write_file(dir.path / "prefix" / "pyvenv.cfg", "home = /usr/bin\n"));
    CHECK_EQ(self_update::managed_elsewhere(program).value_or(""), std::string{"pip (`pip install --upgrade cx-bin`)"});
}

TEST_CASE("process: current_executable is the test program") {
    auto exe = process::current_executable();
    REQUIRE_OK(exe);
    CHECK(exe->is_absolute());
    // CMake builds the tests as cx_unit_tests; `cx test` of cortex as cx_test_unit (tests/unit/).
    const auto stem = exe->stem().string();
    CHECK(stem.starts_with("cx_unit_tests") || stem.starts_with("cx_test_unit"));
}
