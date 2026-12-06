/**
 * @file test_pkg_config.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for pkg-config dependencies and `.pc` files (roadmap 46).
 */
#include "test.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/pkg_config.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <string_view>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Result<Manifest> manifest_with(const TempDir& dir, std::string_view dependency) {
    return parse_manifest(std::format("[package]\nname = \"app\"\n[dependencies]\n{}\n", dependency), dir.path);
}

} // namespace

TEST_CASE("pkg-config: requirements become pkg-config constraints") {
    const auto caret = pkg_config::check("libpng", "libpng16", std::string{"1.6"});
    REQUIRE_OK(caret);
    CHECK_EQ(caret->spec, std::string{"libpng16>=1.6.0"});
    CHECK_EQ(caret->below, std::optional<std::string>{"2.0.0"});
    CHECK_EQ(pkg_config::requires_entry(*caret), std::string{"libpng16 >= 1.6.0"});

    const auto at_least = pkg_config::check("gtk", "gtk4", std::string{">=4.10"});
    REQUIRE_OK(at_least);
    CHECK_EQ(at_least->spec, std::string{"gtk4>=4.10.0"});
    CHECK(!at_least->below.has_value());

    const auto exact = pkg_config::check("z", "zlib", std::string{"=1.3.1"});
    REQUIRE_OK(exact);
    CHECK_EQ(exact->spec, std::string{"zlib=1.3.1"});
    CHECK(!exact->below.has_value());
    CHECK_EQ(pkg_config::requires_entry(*exact), std::string{"zlib = 1.3.1"});

    const auto below = pkg_config::check("z", "zlib", std::string{"<2"});
    REQUIRE_OK(below);
    CHECK_EQ(below->spec, std::string{"zlib"});
    CHECK_EQ(below->below, std::optional<std::string>{"2.0.0"});

    const auto any = pkg_config::check("z", "zlib", std::nullopt);
    REQUIRE_OK(any);
    CHECK_EQ(any->spec, std::string{"zlib"});
    CHECK_EQ(pkg_config::requires_entry(*any), std::string{"zlib"});

    CHECK_ERR(pkg_config::check("z", "zlib", std::string{"not a version"}));
    CHECK_EQ(pkg_config::prefix("lib-png"), std::string{"CX_PC_LIB_PNG"});
}

TEST_CASE("pkg-config: the manifest key") {
    TempDir dir;
    const auto ok = manifest_with(dir, "png = { system = true, pkg-config = \"libpng16\", version = \"1.6\" }");
    REQUIRE_OK(ok);
    REQUIRE(ok->dependencies.size() == 1u);
    CHECK(ok->dependencies.front().kind == Dependency::Kind::System);
    CHECK_EQ(ok->dependencies.front().system.pkg_config, std::optional<std::string>{"libpng16"});
    CHECK_EQ(needed_cx_version(*ok).second, std::string{"dependencies.<name>.pkg-config"});
    // Only with `system = true`, and without find_package's keys.
    CHECK_ERR(manifest_with(dir, "png = { pkg-config = \"libpng16\", version = \"1.6\" }"));
    CHECK_ERR(manifest_with(dir, "png = { vcpkg = true, pkg-config = \"libpng16\" }"));
    CHECK_ERR(manifest_with(dir, "png = { system = \"PNG\", pkg-config = \"libpng16\" }"));
    CHECK_ERR(manifest_with(dir, "png = { system = true, pkg-config = \"libpng16\", components = [\"a\"] }"));
    CHECK_ERR(manifest_with(dir, "png = { system = true, pkg-config = \"libpng16 >= 1.6\" }"));
    CHECK_ERR(manifest_with(dir, "png = { system = true, pkg-config = \"libpng16\", version = \"1.6.x.y\" }"));
}

TEST_CASE("pkg-config: the generated CMake") {
    TempDir dir;
    for (const auto* file : {"src/lib.cpp", "include/app/app.hpp"}) {
        REQUIRE_OK(fs::write_file(dir.path / file, "int f();\n"));
    }
    const auto m = manifest_with(dir, "png = { system = true, pkg-config = \"libpng16\", version = \"1.6\" }");
    REQUIRE_OK(m);
    Resolution res;
    res.root = *m;
    res.root.root = dir.path;
    res.root_dependencies = {"png"};
    ResolvedPackage png;
    png.name = "png";
    png.kind = ResolvedPackage::Kind::System;
    png.declaration = m->dependencies.front();
    res.packages.push_back(png);
    const auto text = generate_cmake(res);
    REQUIRE_OK(text);
    CHECK(text->find("find_package(PkgConfig REQUIRED)") != std::string::npos);
    CHECK(text->find("pkg_check_modules(CX_PC_PNG REQUIRED IMPORTED_TARGET \"libpng16>=1.6.0\")") != std::string::npos);
    CHECK(text->find("if(NOT CX_PC_PNG_VERSION VERSION_LESS \"2.0.0\")") != std::string::npos);
    CHECK(text->find("PkgConfig::CX_PC_PNG") != std::string::npos);
    CHECK(text->find("PKG_CONFIG_SYSROOT_DIR") != std::string::npos);
    // `cx install --lib`: the package config finds it again, and a .pc file is written.
    CHECK(text->find("find_dependency(PkgConfig)") != std::string::npos);
    CHECK(text->find("Requires.private: libpng16 >= 1.6.0") != std::string::npos);
    CHECK(text->find("DESTINATION \"${CMAKE_INSTALL_LIBDIR}/pkgconfig\"") != std::string::npos);
}

TEST_CASE("pkg-config: .pc files") {
    const auto text = pkg_config::pc_template({.name = "app",
                                               .description = "An app",
                                               .version = "1.2.0",
                                               .requires_public = {"gtk4 >= 4.10.0"},
                                               .requires_private = {"zlib"},
                                               .libs = {"app"},
                                               .libs_private = {"dep"},
                                               .defines = {"APP_STATIC_DEFINE"}});
    CHECK(text.starts_with("prefix=${pcfiledir}/@CX_PC_PREFIX@\n"));
    CHECK(text.find("libdir=${prefix}/@CMAKE_INSTALL_LIBDIR@\n") != std::string::npos);
    CHECK(text.find("Version: 1.2.0\n") != std::string::npos);
    CHECK(text.find("Requires: gtk4 >= 4.10.0\n") != std::string::npos);
    CHECK(text.find("Requires.private: zlib\n") != std::string::npos);
    CHECK(text.find("Libs: -L${libdir} -lapp\n") != std::string::npos);
    CHECK(text.find("Libs.private: -ldep\n") != std::string::npos);
    CHECK(text.find("Cflags: -I${includedir} -DAPP_STATIC_DEFINE\n") != std::string::npos);
}
