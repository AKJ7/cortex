#include "test.hpp"

#include "cx/commands/self_update.hpp"
#include "cx/support/process.hpp"

#include <string>

using namespace cx;

namespace {

const std::string kSum(64, 'a');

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

TEST_CASE("process: current_executable is the test program") {
    auto exe = process::current_executable();
    REQUIRE_OK(exe);
    CHECK(exe->is_absolute());
    // CMake builds the tests as cx_unit_tests; `cx test` of cortex as cx_test_unit (tests/unit/).
    const auto stem = exe->stem().string();
    CHECK(stem.starts_with("cx_unit_tests") || stem.starts_with("cx_test_unit"));
}
