/**
 * @file test_dist.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of `cx dist`: archive names, the zip writer, packing, the manifest and the install scripts.
 */
#include "test.hpp"

#include "cx/commands/dist.hpp"
#include "cx/commands/self_update.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/zip.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <system_error>
#include <vector>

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

/** The value of a result, or "error: ..." (Results can't be compared). */
std::string value_of(const Result<std::string>& r) { return r ? *r : "error: " + r.error().message(); }

Result<Manifest> package(const TempDir& dir, std::string_view dist) {
    return fs::write_file(dir.path / "cx.toml",
                          std::format("[package]\nname = \"tool\"\nversion = \"1.2.0\"\n\n[dist]\n{}\n", dist))
        .and_then([&] { return load_manifest(dir.path); });
}

} // namespace

TEST_CASE("dist: platforms and archive names") {
    CHECK_EQ(dist::platform_name(std::string{"x86_64-unknown-linux-musl"}), "x86_64-unknown-linux-musl");
    CHECK(!dist::platform_name(std::nullopt).empty());
    CHECK(dist::for_windows(std::string{"x86_64-pc-windows-msvc"}));
    CHECK(dist::for_windows(std::string{"x86_64-w64-mingw32"}));
    CHECK(!dist::for_windows(std::string{"aarch64-apple-darwin"}));
#ifdef _WIN32
    CHECK(dist::for_windows(std::nullopt));
#else
    CHECK(!dist::for_windows(std::nullopt));
#endif
    CHECK_EQ(dist::archive_name("tool", "1.2.0", "linux-x86_64", false), "tool-1.2.0-linux-x86_64.tar.gz");
    CHECK_EQ(dist::archive_name("tool", "1.2.0", "x86_64-pc-windows-msvc", true),
             "tool-1.2.0-x86_64-pc-windows-msvc.zip");
}

TEST_CASE("zip: written archives read back, byte for byte the same every time") {
    std::vector<zip::File> files{{.path = "top/bin/tool", .content = std::string(4000, 'x'), .executable = true},
                                 {.path = "top/README.md", .content = "hi\n", .executable = false},
                                 {.path = "top/empty", .content = "", .executable = false}};
    const auto archive = zip::write(files, 1700000000);
    REQUIRE_OK(archive);
    const auto entries = zip::entries(*archive);
    REQUIRE_OK(entries);
    REQUIRE(entries->size() == 3);
    // Sorted by path; the large file is deflated, the small ones stored.
    CHECK_EQ((*entries)[0].name, "top/README.md");
    CHECK_EQ((*entries)[1].name, "top/bin/tool");
    CHECK_EQ((*entries)[1].method, 8);
    CHECK_EQ((*entries)[1].mode & 0777U, 0755U);
    CHECK_EQ((*entries)[0].mode & 0777U, 0644U);
    CHECK_EQ(value_of(zip::read(*archive, (*entries)[1])), std::string(4000, 'x'));
    CHECK_EQ(value_of(zip::read(*archive, (*entries)[0])), "hi\n");
    CHECK_EQ(value_of(zip::read(*archive, (*entries)[2])), "");
    std::reverse(files.begin(), files.end());
    CHECK_EQ(value_of(zip::write(files, 1700000000)), *archive);
    CHECK(value_of(zip::write(files, 1800000000)) != *archive);
    CHECK_ERR(zip::write({{.path = "/abs", .content = "", .executable = false}}));
    CHECK_ERR(zip::write({{.path = "a\\b", .content = "", .executable = false}}));
    // Before 1980 (the oldest MS-DOS date) still writes an archive.
    CHECK_OK(zip::write({{.path = "a", .content = "", .executable = false}}, 0));
}

TEST_CASE("dist: packing, collecting and scanning archives") {
    TempDir dir;
    const auto stage = dir.path / "stage";
    REQUIRE_OK(fs::write_file(stage / "bin" / "tool", "program"));
    REQUIRE_OK(fs::write_file(stage / "share" / "doc" / "tool.txt", "doc"));
    std::filesystem::permissions(stage / "bin" / "tool", std::filesystem::perms::owner_exec,
                                 std::filesystem::perm_options::add);
    REQUIRE_OK(fs::write_file(dir.path / "pkg" / "README.md", "readme"));
    REQUIRE_OK(fs::write_file(dir.path / "pkg" / "docs" / "a.txt", "a"));
    REQUIRE_OK(fs::write_file(dir.path / "pkg" / "target" / "junk.txt", "junk"));
    // Programs move from bin/ to the top; other installed files keep their place.
    const auto files = dist::collect(stage, dir.path / "pkg", {"README.md", "docs/*.txt", "completions/*"});
    REQUIRE_OK(files);
    REQUIRE(files->size() == 4);
    CHECK_EQ((*files)[0].path, "README.md");
    CHECK_EQ((*files)[1].path, "docs/a.txt");
    CHECK_EQ((*files)[2].path, "share/doc/tool.txt");
    CHECK_EQ((*files)[3].path, "tool");
#ifndef _WIN32
    CHECK((*files)[3].executable);
#endif
    CHECK(!(*files)[0].executable);
    // A file named outright must exist; a glob may match nothing (`completions/*` above).
    const auto missing = dist::collect(stage, dir.path / "pkg", {"LICENSE"});
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("`dist.include`: `LICENSE` matches no file"));

    const auto tarball = dist::pack(*files, "tool-1.2.0-linux-x86_64", false, 1700000000);
    REQUIRE_OK(tarball);
    CHECK_EQ(value_of(dist::pack(*files, "tool-1.2.0-linux-x86_64", false, 1700000000)), *tarball);
    REQUIRE_OK(archive::extract_tar_gz(*tarball, dir.path / "unpacked"));
    CHECK_EQ(value_of(fs::read_file(dir.path / "unpacked" / "tool-1.2.0-linux-x86_64" / "tool")), "program");
    const auto zipped = dist::pack(*files, "tool-1.2.0-x86_64-pc-windows-msvc", true, 1700000000);
    REQUIRE_OK(zipped);
    const auto entries = zip::entries(*zipped);
    REQUIRE_OK(entries);
    CHECK_EQ(entries->front().name, "tool-1.2.0-x86_64-pc-windows-msvc/README.md");

    const auto out = dir.path / "dist";
    REQUIRE_OK(fs::write_file(out / "tool-1.2.0-linux-x86_64.tar.gz", *tarball));
    REQUIRE_OK(fs::write_file(out / "tool-1.2.0-x86_64-pc-windows-msvc.zip", *zipped));
    REQUIRE_OK(fs::write_file(out / "tool-1.1.0-linux-x86_64.tar.gz", "an older version"));
    REQUIRE_OK(fs::write_file(out / "tool-1.2.0.cdx.json", "{}"));
    const auto release = dist::scan(out, "tool", Version{1, 2, 0, {}, {}});
    REQUIRE_OK(release);
    REQUIRE(release->assets.size() == 2);
    CHECK_EQ(release->assets[0].platform, "linux-x86_64");
    CHECK_EQ(release->assets[0].sha256, sha256_hex(*tarball));
    CHECK_EQ(release->assets[1].platform, "x86_64-pc-windows-msvc");
    // The manifest is a cx-release.toml, which cx self update's reader accepts.
    const auto reread = self_update::parse_release(self_update::format_release(*release), "dist-manifest.toml");
    REQUIRE_OK(reread);
    CHECK_EQ(reread->assets.size(), 2U);
    CHECK_EQ(dist::sha256sums(*release), std::format("{}  tool-1.2.0-linux-x86_64.tar.gz\n{}  "
                                                     "tool-1.2.0-x86_64-pc-windows-msvc.zip\n",
                                                     sha256_hex(*tarball), sha256_hex(*zipped)));
    CHECK_ERR(dist::scan(out, "tool", Version{2, 0, 0, {}, {}}));
}

TEST_CASE("dist: install scripts") {
    const dist::Installer installer{.name = "my-tool", .url = "https://github.com/me/my-tool/releases/"};
    const auto shell = dist::shell_installer(installer);
    CHECK(shell.starts_with("#!/bin/sh\n"));
    CHECK(shell.contains("base=\"${MY_TOOL_INSTALL_URL:-https://github.com/me/my-tool/releases}\""));
    CHECK(shell.contains("MY_TOOL_INSTALL_DIR"));
    CHECK(shell.contains("my-tool-install: %s"));
    CHECK(shell.contains("dist-manifest.toml"));
    CHECK(dist::shell_installer({.name = "t", .url = "https://x", .manifest = "release.toml"})
              .contains("\"$release/release.toml\""));
    CHECK(!shell.contains("@"));
    const auto powershell = dist::powershell_installer(installer);
    CHECK(powershell.contains("$env:MY_TOOL_INSTALL_URL"));
    CHECK(powershell.contains("'https://github.com/me/my-tool/releases'"));
    CHECK(!powershell.contains("@NAME@"));
    CHECK(!powershell.contains("@PREFIX@"));
}

TEST_CASE("dist: the [dist] table") {
    TempDir dir;
    const auto full = package(dir, "targets = [\"x86_64-unknown-linux-musl\"]\ninclude = [\"README.md\"]\n"
                                   "installers = [\"shell\"]\nsbom = true\nprofile = \"dist\"\n"
                                   "url = \"https://example.com/releases\"\nmanifest = \"release.toml\"\n"
                                   "strip = true\n");
    REQUIRE_OK(full);
    REQUIRE(full->dist.has_value());
    CHECK_EQ(full->dist->targets, std::vector<std::string>{"x86_64-unknown-linux-musl"});
    CHECK(full->dist->sbom);
    CHECK_EQ(full->dist->profile, std::optional<std::string>{"dist"});
    CHECK_EQ(full->dist->manifest, std::optional<std::string>{"release.toml"});
    CHECK(full->dist->strip);
    CHECK_ERR(package(dir, "manifest = \"../x.toml\"\n"));
    CHECK_ERR(package(dir, "manifest = \"x.json\"\n"));
    CHECK_EQ(needed_cx_version(*full).second, "[dist]");
    const auto unknown = package(dir, "installers = [\"msi\"]\nurl = \"https://example.com\"\n");
    REQUIRE(!unknown);
    CHECK(unknown.error().message().contains("unknown installer `msi`"));
    const auto no_url = package(dir, "installers = [\"shell\"]\n");
    REQUIRE(!no_url);
    CHECK(no_url.error().message().contains("`dist.installers` needs `dist.url`"));
    CHECK_ERR(package(dir, "url = \"ftp://example.com\"\n"));
    CHECK_ERR(package(dir, "targets = [\"a b\"]\n"));
}
