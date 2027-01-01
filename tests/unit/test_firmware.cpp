/**
 * @file test_firmware.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for bare-metal builds: `[target.<...>.build]`, linker scripts, the freestanding
 *        check and ELF section sizes.
 */
#include "test.hpp"

#include "cx/buildsys/firmware.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/workspace.hpp"
#include "cx/support/fs.hpp"

#include <cstdint>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <tuple>
#include <vector>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-firmware-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Result<Manifest> load(const TempDir& dir, std::string_view extra) {
    return fs::write_file(dir.path / "cx.toml", std::format("[package]\nname = \"fw\"\n{}", extra)).and_then([&] {
        return load_manifest(dir.path);
    });
}

/// Appends a little-endian number of `size` bytes.
void put(std::string& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        out += static_cast<char>((value >> (8 * i)) & 0xff);
    }
}

/// A 32-bit little-endian ELF file with only section headers: (type, flags, size) each.
std::string elf32(const std::vector<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>>& sections) {
    std::string out = "\x7f"
                      "ELF";
    out += '\x01'; // 32-bit
    out += '\x01'; // little-endian
    out.resize(0x20, '\0');
    put(out, 0x40, 4); // e_shoff
    out.resize(0x2E, '\0');
    put(out, 40, 2); // e_shentsize
    put(out, sections.size(), 2);
    out.resize(0x40, '\0');
    for (const auto& [type, flags, size] : sections) {
        std::string header(40, '\0');
        std::string fields;
        put(fields, 0, 4);
        put(fields, type, 4);
        put(fields, flags, 4);
        header.replace(0, fields.size(), fields);
        std::string length;
        put(length, size, 4);
        header.replace(0x14, 4, length);
        out += header;
    }
    return out;
}

} // namespace

TEST_CASE("firmware: [target.<...>.build] in cx.toml") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "memory.x", "MEMORY {}\n"));
    const auto m = load(dir, R"([target.'cfg(target_os = "none")'.build]
freestanding = true
linker-script = "memory.x"
binary-formats = ["elf", "bin", "hex"]

[target.thumbv7em-none-eabihf.build]
binary-formats = ["elf", "bin", "hex"]
)");
    REQUIRE_OK(m);
    REQUIRE(m->target_builds.size() == 2u);
    // Only firmware settings: the triple's section doesn't make `--target` buildable by itself.
    CHECK(m->platforms.empty());
    const Resolution res;
    const auto none = firmware::settings_for(*m, cfg::from_triple("thumbv7em-none-eabihf"), res);
    REQUIRE_OK(none);
    CHECK(none->freestanding);
    CHECK_EQ(none->linker_script, std::optional{(dir.path / "memory.x").lexically_normal()});
    CHECK_EQ(none->binary_formats, (std::vector<std::string>{"elf", "bin", "hex"}));
    const auto args = firmware::cmake_args(*none);
    CHECK_EQ(args[0], std::string{"-DCX_FREESTANDING=ON"});
    CHECK_EQ(args[2], std::string{"-DCX_BINARY_FORMATS=bin;hex"}); // the ELF program needs no step
    // The host has an operating system: nothing applies.
    const auto host = firmware::settings_for(*m, cfg::from_triple("x86_64-linux-gnu"), res);
    REQUIRE_OK(host);
    CHECK(!host->any());

    CHECK_ERR(load(dir, "[target.'cfg(target_os = \"none\")'.build]\nbinary-formats = [\"srec\"]\n"));
    CHECK_ERR(load(dir, "[target.'cfg(target_os = \"none\")'.build]\nfreestanding = \"yes\"\n"));
    // Two sections that apply and disagree.
    const auto conflict = load(dir, "[target.'cfg(target_os = \"none\")'.build]\nfreestanding = true\n"
                                    "[target.thumbv7m-none-eabi.build]\nfreestanding = false\n");
    REQUIRE_OK(conflict);
    CHECK_ERR(firmware::settings_for(*conflict, cfg::from_triple("thumbv7m-none-eabi"), res));
}

TEST_CASE("firmware: linker scripts of dependencies, and the freestanding check") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "bsp" / "memory.x", "MEMORY {}\n"));
    Resolution res;
    ResolvedPackage bsp;
    bsp.name = "stm32f4-hal";
    bsp.source_dir = dir.path / "bsp";
    Manifest bsp_manifest;
    bsp_manifest.name = "stm32f4-hal";
    bsp.manifest = bsp_manifest;
    res.packages.push_back(bsp);
    const auto script = firmware::resolve_linker_script("{pkg:stm32f4-hal}/memory.x", dir.path, res);
    REQUIRE_OK(script);
    CHECK_EQ(*script, (dir.path / "bsp" / "memory.x").lexically_normal());
    const auto unknown = firmware::resolve_linker_script("{pkg:other}/memory.x", dir.path, res);
    REQUIRE(!unknown);
    CHECK(unknown.error().message().contains("`other`"));
    CHECK_ERR(firmware::resolve_linker_script("missing.x", dir.path, res));

    // A dependency that doesn't say it works freestanding is refused.
    const auto hosted = firmware::check_freestanding(res);
    REQUIRE(!hosted);
    CHECK(hosted.error().message().contains("`stm32f4-hal`"));
    CHECK(hosted.error().message().contains("freestanding = true"));
    res.packages.front().manifest->freestanding = true;
    CHECK_OK(firmware::check_freestanding(res));
}

TEST_CASE("firmware: QEMU's emulated boards get arguments as the kernel's command line") {
    using Words = std::vector<std::string>;
    const Words board{"/usr/bin/qemu-system-arm", "-machine", "lm3s6965evb", "-kernel"};
    CHECK(firmware::boots_kernel(board));
    CHECK(!firmware::boots_kernel({}));
    CHECK(!firmware::boots_kernel({"qemu-aarch64", "-L", "/sysroot"})); // the user mode passes arguments on
    CHECK(!firmware::boots_kernel({"qemu-system-arm", "-M", "virt", "-device"}));
    CHECK_EQ(firmware::run_command(board, "fw", {"--cx-list"}),
             (Words{"/usr/bin/qemu-system-arm", "-machine", "lm3s6965evb", "-kernel", "fw", "-append", "--cx-list"}));
    CHECK_EQ(firmware::run_command(board, "fw", {"a", "b c"}).back(), std::string{"a b c"});
    CHECK_EQ(firmware::run_command(board, "fw", {}).back(), std::string{"fw"});
    CHECK_EQ(firmware::run_command({"qemu-arm"}, "fw", {"a", "b c"}), (Words{"qemu-arm", "fw", "a", "b c"}));
    CHECK_EQ(firmware::run_command({}, "fw", {"a"}), (Words{"fw", "a"}));
}

TEST_CASE("firmware: a workspace's settings apply to its members, which needn't say `freestanding`") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "memory.x", "MEMORY {}\n"));
    REQUIRE_OK(fs::write_file(dir.path / "app" / "cx.toml", "[package]\nname = \"app\"\n"));
    REQUIRE_OK(fs::write_file(dir.path / "cx.toml", R"([workspace]
members = ["app"]

[target.'cfg(target_os = "none")'.build]
freestanding = true
linker-script = "memory.x"
)"));
    const auto ws = load_workspace(dir.path);
    REQUIRE_OK(ws);
    const auto root = workspace_root_manifest(*ws, {});
    const auto board = cfg::from_triple("thumbv7m-none-eabi");
    CHECK(firmware::is_freestanding(root, board));
    CHECK(!firmware::is_freestanding(root, cfg::from_triple("x86_64-linux-gnu")));
    Resolution res;
    res.root = root;
    const auto settings = firmware::settings_for(root, board, res);
    REQUIRE_OK(settings);
    CHECK_EQ(settings->linker_script, std::optional{(dir.path / "memory.x").lexically_normal()});

    ResolvedPackage app;
    app.name = "app";
    app.manifest = ws->members.front();
    res.packages.push_back(app);
    CHECK_OK(firmware::check_freestanding(res));
    ResolvedPackage other = app;
    other.name = "other";
    res.packages.push_back(other);
    CHECK_ERR(firmware::check_freestanding(res));

    // The same checks as in a package.
    REQUIRE_OK(fs::write_file(dir.path / "cx.toml",
                              "[workspace]\nmembers = [\"app\"]\n[target.thumbv7m-none-eabi.build]\nbinary-formats = "
                              "[\"srec\"]\n"));
    CHECK_ERR(load_workspace(dir.path));
}

TEST_CASE("firmware: ELF section sizes") {
    constexpr std::uint32_t kProgBits = 1;
    constexpr std::uint32_t kNoBits = 8;
    constexpr std::uint32_t kAlloc = 2;
    constexpr std::uint32_t kWrite = 1;
    constexpr std::uint32_t kExec = 4;
    const auto file = elf32({{0, 0, 0},                         // the null section
                             {kProgBits, kAlloc | kExec, 1000}, // .text
                             {kProgBits, kAlloc, 200},          // .rodata
                             {kProgBits, kAlloc | kWrite, 30},  // .data
                             {kNoBits, kAlloc | kWrite, 400},   // .bss
                             {kProgBits, 0, 5000}});            // .debug_info: not loaded
    const auto size = firmware::elf_size(file);
    REQUIRE_OK(size);
    CHECK_EQ(size->text, std::uint64_t{1200});
    CHECK_EQ(size->data, std::uint64_t{30});
    CHECK_EQ(size->bss, std::uint64_t{400});
    CHECK_ERR(firmware::elf_size("MZ not an ELF file at all, but long enough to have a header......"));
    CHECK_ERR(firmware::elf_size(file.substr(0, 100)));
}
