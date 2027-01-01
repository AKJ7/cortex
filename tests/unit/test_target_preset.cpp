/**
 * @file test_target_preset.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for target presets: each preset's settings from a fake SDK layout.
 */
#include "test.hpp"

#include "cx/buildsys/target_preset.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <map>
#include <random>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-preset-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// A machine with the given variables, programs and command outputs, and nothing else.
presets::Environment fake(std::map<std::string, std::string, std::less<>> variables,
                          std::map<std::string, std::string, std::less<>> programs = {},
                          std::map<std::string, std::string, std::less<>> outputs = {}) {
    presets::Environment env;
    env.variable = [variables](std::string_view name) -> std::optional<std::string> {
        auto it = variables.find(name);
        return it == variables.end() ? std::nullopt : std::optional{it->second};
    };
    env.program = [programs](std::string_view name) -> std::optional<std::filesystem::path> {
        auto it = programs.find(name);
        return it == programs.end() ? std::nullopt : std::optional<std::filesystem::path>{it->second};
    };
    env.output = [outputs](const std::vector<std::string>& argv) -> std::optional<std::string> {
        std::string key;
        for (const auto& word : argv) {
            key += (key.empty() ? "" : " ") + word;
        }
        auto it = outputs.find(key);
        return it == outputs.end() ? std::nullopt : std::optional{it->second};
    };
    env.cx = "/opt/cx/bin/cx";
    return env;
}

} // namespace

TEST_CASE("presets: Emscripten from EMSDK, em-config or emcc") {
    TempDir tmp;
    const auto file =
        tmp.path / "emsdk" / "upstream" / "emscripten" / "cmake" / "Modules" / "Platform" / "Emscripten.cmake";
    REQUIRE_OK(fs::write_file(file, ""));
    auto s = presets::settings("wasm32-unknown-emscripten", {},
                               fake({{"EMSDK", (tmp.path / "emsdk").string()}}, {{"node", "/usr/bin/node"}}));
    REQUIRE_OK(s);
    CHECK(s->toolchain_file == file.lexically_normal());
    CHECK(s->runner == std::vector<std::string>{"node"});
    CHECK(s->notes.empty());
    // em-config's EMSCRIPTEN_ROOT, and a note when node is missing.
    auto via_config = presets::settings(
        "wasm32-unknown-emscripten", {},
        fake({}, {}, {{"em-config EMSCRIPTEN_ROOT", (tmp.path / "emsdk" / "upstream" / "emscripten").string()}}));
    REQUIRE_OK(via_config);
    CHECK(via_config->toolchain_file == file.lexically_normal());
    REQUIRE(via_config->notes.size() == 1u);
    CHECK(via_config->notes[0].contains("node"));
    // emcc in PATH, next to its cmake/ directory.
    REQUIRE_OK(fs::write_file(tmp.path / "emsdk" / "upstream" / "emscripten" / "emcc", ""));
    auto via_emcc =
        presets::settings("wasm32-unknown-emscripten", {},
                          fake({}, {{"emcc", (tmp.path / "emsdk" / "upstream" / "emscripten" / "emcc").string()}}));
    REQUIRE_OK(via_emcc);
    auto missing = presets::settings("wasm32-unknown-emscripten", {}, fake({}));
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("EMSDK"));
}

TEST_CASE("presets: WASI from WASI_SDK_PATH") {
    TempDir tmp;
    REQUIRE_OK(fs::write_file(tmp.path / "share" / "cmake" / "wasi-sdk.cmake", ""));
    auto s = presets::settings("wasm32-wasip1", {}, fake({{"WASI_SDK_PATH", tmp.path.string()}}));
    REQUIRE_OK(s);
    CHECK(s->toolchain_file == (tmp.path / "share" / "cmake" / "wasi-sdk.cmake").lexically_normal());
    CHECK(s->runner == std::vector<std::string>{"wasmtime"});
    // The WASI preview 1 file wins when the SDK has it.
    REQUIRE_OK(fs::write_file(tmp.path / "share" / "cmake" / "wasi-sdk-p1.cmake", ""));
    s = presets::settings("wasm32-wasip1", {}, fake({{"WASI_SDK_PATH", tmp.path.string()}}));
    REQUIRE_OK(s);
    CHECK(s->toolchain_file->filename() == "wasi-sdk-p1.cmake");
    CHECK_ERR(presets::settings("wasm32-wasip1", {}, fake({{"WASI_SDK_PATH", (tmp.path / "nope").string()}})));
    CHECK_ERR(presets::settings("wasm32-wasip1", {}, fake({})));
}

TEST_CASE("presets: Android ABIs, API levels and the built-in runner") {
    TempDir tmp;
    REQUIRE_OK(fs::write_file(tmp.path / "ndk" / "build" / "cmake" / "android.toolchain.cmake", ""));
    const auto env = fake({{"ANDROID_NDK_ROOT", (tmp.path / "ndk").string()}}, {{"adb", "/usr/bin/adb"}});
    auto arm = presets::settings("aarch64-linux-android", {.api = "26"}, env);
    REQUIRE_OK(arm);
    CHECK(arm->cmake_defines ==
          std::map<std::string, std::string>{{"ANDROID_ABI", "arm64-v8a"}, {"ANDROID_PLATFORM", "android-26"}});
    CHECK(arm->runner == std::vector<std::string>{"/opt/cx/bin/cx", "__run-android"});
    auto x86 = presets::settings("x86_64-linux-android", {}, env);
    REQUIRE_OK(x86);
    CHECK(x86->cmake_defines.find("ANDROID_ABI")->second == "x86_64");
    CHECK(x86->cmake_defines.find("ANDROID_PLATFORM")->second == "android-24");
    CHECK_ERR(presets::settings("aarch64-linux-android", {.api = "S"}, env));
    CHECK_ERR(presets::settings("aarch64-linux-android", {}, fake({})));
}

TEST_CASE("presets: iOS devices and the simulator through xcrun") {
    const auto env = fake({}, {}, {{"xcrun --sdk iphonesimulator --show-sdk-path", "/Xcode/iPhoneSimulator.sdk"}});
    auto sim = presets::settings("aarch64-apple-ios-sim", {}, env);
    REQUIRE_OK(sim);
    CHECK(sim->cmake_defines.find("CMAKE_SYSTEM_NAME")->second == "iOS");
    CHECK(sim->cmake_defines.find("CMAKE_OSX_SYSROOT")->second == "iphonesimulator");
    CHECK(sim->cmake_defines.find("CMAKE_OSX_DEPLOYMENT_TARGET")->second == "15.0");
    CHECK(sim->runner == std::vector<std::string>{"xcrun", "simctl", "spawn", "booted"});
    CHECK(!sim->toolchain_file);
    CHECK_ERR(presets::settings("aarch64-apple-ios", {}, env)); // no iphoneos SDK on this fake machine
    CHECK_ERR(presets::settings("riscv64-unknown-elf", {}, env));
    CHECK(presets::find("aarch64-apple-ios").has_value());
    CHECK(!presets::find("x86_64-unknown-linux-gnu").has_value());
}

TEST_CASE("presets: the config section parses back into the same target") {
    presets::Settings s;
    s.toolchain_file = "/ndk/build/cmake/android.toolchain.cmake";
    s.runner = {"/opt/cx/bin/cx", "__run-android"};
    s.cmake_defines = {{"ANDROID_ABI", "arm64-v8a"}, {"ANDROID_PLATFORM", "android-24"}};
    s.sdk = "/ndk";
    const auto text = presets::config_section("aarch64-linux-android", s);
    CHECK(text.contains("# Written by `cx target add aarch64-linux-android` (SDK: /ndk)"));
    auto doc = toml::parse(text);
    REQUIRE_OK(doc);
    const auto* targets = toml::find(*doc, "target");
    REQUIRE(targets != nullptr && targets->is_table());
    const auto* table = toml::find(targets->as_table(), "aarch64-linux-android");
    REQUIRE(table != nullptr && table->is_table());
    auto platform = parse_platform(table->as_table(), "aarch64-linux-android", "", "config.toml");
    REQUIRE_OK(platform);
    CHECK(platform->runner == std::optional<std::vector<std::string>>{s.runner});
    CHECK(platform->cmake_defines == std::optional<std::map<std::string, std::string>>{s.cmake_defines});
    // The values reach CMake as -D arguments.
    Toolchain toolchain;
    toolchain.cmake_defines = *platform->cmake_defines;
    const auto args = toolchain.cmake_args();
    CHECK(std::ranges::contains(args, std::string{"-DANDROID_ABI=arm64-v8a"}));
    CHECK(std::ranges::contains(args, std::string{"-DANDROID_PLATFORM=android-24"}));
}

TEST_CASE("presets: cmake-defines values and names") {
    const auto parse = [](std::string_view body) {
        auto doc = toml::parse(body);
        return doc.and_then([](const toml::Table& t) { return parse_platform(t, "x-y-z", "", "config.toml"); });
    };
    auto ok = parse("cmake-defines = { A = \"1\", B = 2, C = true }\n");
    REQUIRE_OK(ok);
    CHECK(ok->cmake_defines ==
          std::optional<std::map<std::string, std::string>>{{{"A", "1"}, {"B", "2"}, {"C", "ON"}}});
    CHECK_ERR(parse("cmake-defines = { \"A B\" = \"1\" }\n"));
    CHECK_ERR(parse("cmake-defines = { A = [1] }\n"));
}

TEST_CASE("presets: shell quoting for adb") {
    CHECK_EQ(presets::shell_quote("plain-arg_1.txt"), std::string{"plain-arg_1.txt"});
    CHECK_EQ(presets::shell_quote("two words"), std::string{"'two words'"});
    CHECK_EQ(presets::shell_quote("it's"), std::string{"'it'\\''s'"});
    CHECK_EQ(presets::shell_quote(""), std::string{"''"});
    CHECK_EQ(presets::shell_quote("$HOME;rm"), std::string{"'$HOME;rm'"});
}

/// A CMake value a preset sets, or "" (without std::map::at, which throws).
std::string define(const presets::Settings& s, std::string_view key) {
    const auto it = s.cmake_defines.find(std::string{key});
    return it == s.cmake_defines.end() ? std::string{} : it->second;
}

TEST_CASE("presets: bare-metal targets with GNU cross compilers and QEMU") {
    const auto arm = fake({}, {{"arm-none-eabi-gcc", "/opt/arm/bin/arm-none-eabi-gcc"},
                               {"arm-none-eabi-g++", "/opt/arm/bin/arm-none-eabi-g++"},
                               {"qemu-system-arm", "/usr/bin/qemu-system-arm"}});
    const auto s = presets::settings("thumbv7m-none-eabi", {}, arm);
    REQUIRE_OK(s);
    CHECK_EQ(s->cc, std::optional<std::filesystem::path>{"/opt/arm/bin/arm-none-eabi-gcc"});
    CHECK_EQ(define(*s, "CMAKE_SYSTEM_NAME"), std::string{"Generic"});
    CHECK_EQ(define(*s, "CMAKE_TRY_COMPILE_TARGET_TYPE"), std::string{"STATIC_LIBRARY"});
    CHECK_EQ(define(*s, "CMAKE_C_FLAGS_INIT"), std::string{"-mcpu=cortex-m3 -mthumb -mfloat-abi=soft"});
    CHECK(define(*s, "CMAKE_EXE_LINKER_FLAGS_INIT").contains("--specs=rdimon.specs"));
    CHECK(s->runner == (std::vector<std::string>{"qemu-system-arm", "-machine", "lm3s6965evb", "-nographic",
                                                 "-semihosting-config", "enable=on,target=native", "-kernel"}));
    const auto section = presets::config_section("thumbv7m-none-eabi", *s);
    CHECK(section.contains("[target.thumbv7m-none-eabi]\n"));
    CHECK(section.contains("cc = \"/opt/arm/bin/arm-none-eabi-gcc\"\n"));
    CHECK(section.contains("cxx = \"/opt/arm/bin/arm-none-eabi-g++\"\n"));

    // The hard-float Cortex-M4 and RISC-V get their own flags; RISC-V's QEMU boots without firmware.
    const auto hf = presets::settings("thumbv7em-none-eabihf", {}, arm);
    REQUIRE_OK(hf);
    CHECK(define(*hf, "CMAKE_CXX_FLAGS_INIT").contains("-mfloat-abi=hard -mfpu=fpv4-sp-d16"));
    const auto riscv = fake({}, {{"riscv64-unknown-elf-gcc", "/r/gcc"}, {"riscv64-unknown-elf-g++", "/r/g++"}});
    const auto rv = presets::settings("riscv32imac-unknown-none-elf", {}, riscv);
    REQUIRE_OK(rv);
    CHECK_EQ(define(*rv, "CMAKE_C_FLAGS_INIT"), std::string{"-march=rv32imac -mabi=ilp32"});
    CHECK(std::ranges::contains(rv->runner, std::string{"none"}));
    CHECK(std::ranges::any_of(rv->notes, [](const std::string& n) { return n.contains("qemu-system-riscv32"); }));
    // A dotted triple is quoted as a TOML key.
    const auto v8 = presets::settings("thumbv8m.main-none-eabi", {}, arm);
    REQUIRE_OK(v8);
    CHECK(presets::config_section("thumbv8m.main-none-eabi", *v8).contains("[target.\"thumbv8m.main-none-eabi\"]"));

    // cx's own cross compiler, when PATH has none; PATH's wins otherwise.
    auto managed = fake({});
    managed.managed = [](std::string_view target) -> Result<std::optional<compilers::Installed>> {
        if (target != "arm-none-eabi") {
            return std::nullopt;
        }
        return compilers::Installed{
            .family = compilers::Family::Gcc, .version = "15.3.0", .dir = "/cache/gcc", .target = std::string{target}};
    };
    const auto own = presets::settings("thumbv7m-none-eabi", {}, managed);
    REQUIRE_OK(own);
#ifdef _WIN32
    const std::string exe = ".exe";
#else
    const std::string exe;
#endif
    CHECK_EQ(own->cc, std::optional<std::filesystem::path>{"/cache/gcc/bin/arm-none-eabi-gcc" + exe});
    CHECK_EQ(own->cxx, std::optional<std::filesystem::path>{"/cache/gcc/bin/arm-none-eabi-g++" + exe});
    CHECK_ERR(presets::settings("riscv32imac-unknown-none-elf", {}, managed));
    auto both = arm;
    both.managed = managed.managed;
    CHECK_EQ(presets::settings("thumbv7m-none-eabi", {}, both)->cc,
             std::optional<std::filesystem::path>{"/opt/arm/bin/arm-none-eabi-gcc"});

    // No cross compiler: the message says which one to install.
    const auto missing = presets::settings("thumbv6m-none-eabi", {}, fake({}));
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("arm-none-eabi-gcc"));
    // ESP32 has no QEMU runner: a note says to set a flashing tool.
    const auto esp =
        presets::settings("xtensa-esp32-none-elf", {},
                          fake({}, {{"xtensa-esp32-elf-gcc", "/e/gcc"}, {"xtensa-esp32-elf-g++", "/e/g++"}}));
    REQUIRE_OK(esp);
    CHECK(esp->runner.empty());
}
