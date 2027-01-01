/**
 * @file target_preset.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The WebAssembly, Android and iOS presets and the Android runner.
 */
#include "cx/buildsys/target_preset.hpp"

#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <format>
#include <system_error>

namespace cx::presets {
namespace {

using std::filesystem::path;

constexpr std::string_view kAndroidDir = "/data/local/tmp/cx";

std::string trimmed(std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) {
        return {};
    }
    return std::string{text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1)};
}

/// The first of `candidates` that is a file.
std::optional<path> first_file(const std::vector<path>& candidates) {
    for (const auto& candidate : candidates) {
        if (fs::is_regular_file(candidate)) {
            return candidate.lexically_normal();
        }
    }
    return std::nullopt;
}

/// The runner's program, with a note when it isn't installed.
void use_runner(Settings& out, const Environment& env, std::vector<std::string> runner, std::string_view why) {
    if (!env.program(runner.front())) {
        out.notes.push_back(std::format("`{}` isn't in PATH; install it: {}", runner.front(), why));
    }
    out.runner = std::move(runner);
}

Result<Settings> emscripten(const Environment& env) {
    Settings out;
    std::vector<path> candidates;
    const auto platform_file = path{"cmake"} / "Modules" / "Platform" / "Emscripten.cmake";
    if (const auto emsdk = env.variable("EMSDK")) {
        candidates.push_back(path{*emsdk} / "upstream" / "emscripten" / platform_file);
    }
    if (const auto root = env.output({"em-config", "EMSCRIPTEN_ROOT"})) {
        candidates.push_back(path{*root} / platform_file);
    }
    if (const auto emcc = env.program("emcc")) {
        std::error_code ec;
        const auto real = std::filesystem::weakly_canonical(*emcc, ec);
        candidates.push_back((ec ? *emcc : real).parent_path() / platform_file);
    }
    auto file = first_file(candidates);
    if (!file) {
        return fail("no Emscripten SDK found: set `EMSDK` to your emsdk directory (`source ./emsdk_env.sh` does), or "
                    "put `emcc` in PATH");
    }
    out.toolchain_file = *file;
    out.sdk = file->parent_path().parent_path().parent_path().parent_path().generic_string();
    use_runner(out, env, {"node"}, "`cx run` and `cx test` run the programs' `.js` files with Node.js");
    return out;
}

Result<Settings> wasi(const Environment& env) {
    Settings out;
    const auto sdk = env.variable("WASI_SDK_PATH");
    if (!sdk) {
        return fail("no WASI SDK found: set `WASI_SDK_PATH` to your wasi-sdk directory");
    }
    auto file = first_file(
        {path{*sdk} / "share" / "cmake" / "wasi-sdk-p1.cmake", path{*sdk} / "share" / "cmake" / "wasi-sdk.cmake"});
    if (!file) {
        return fail("`WASI_SDK_PATH` is `{}`, which has no `share/cmake/wasi-sdk.cmake`; point it at a wasi-sdk "
                    "release",
                    *sdk);
    }
    out.toolchain_file = *file;
    out.sdk = path{*sdk}.lexically_normal().generic_string();
    use_runner(out, env, {"wasmtime"}, "`cx run` and `cx test` run the programs with wasmtime");
    return out;
}

Result<Settings> android(std::string_view abi, const Options& options, const Environment& env) {
    Settings out;
    std::optional<std::string> ndk;
    for (std::string_view variable : {"ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK"}) {
        if ((ndk = env.variable(variable))) {
            break;
        }
    }
    if (!ndk) {
        return fail("no Android NDK found: set `ANDROID_NDK_HOME` (or `ANDROID_NDK_ROOT`) to the NDK's directory");
    }
    auto file = first_file({path{*ndk} / "build" / "cmake" / "android.toolchain.cmake"});
    if (!file) {
        return fail("`{}` has no `build/cmake/android.toolchain.cmake`; point `ANDROID_NDK_HOME` at an NDK", *ndk);
    }
    const auto api = options.api.value_or("24");
    if (api.empty() || !std::ranges::all_of(api, [](unsigned char c) { return std::isdigit(c) != 0; })) {
        return fail("`--api {}`: an Android API level is a number, e.g. `--api 26`", api);
    }
    out.toolchain_file = *file;
    out.sdk = path{*ndk}.lexically_normal().generic_string();
    out.cmake_defines = {{"ANDROID_ABI", std::string{abi}}, {"ANDROID_PLATFORM", "android-" + api}};
    if (!env.program("adb")) {
        out.notes.push_back("`adb` isn't in PATH; install Android's platform tools: `cx run` and `cx test` push the "
                            "programs to a device or emulator with it");
    }
    out.runner = {env.cx.generic_string(), "__run-android"};
    return out;
}

Result<Settings> ios(bool simulator, const Options& options, const Environment& env) {
    Settings out;
    const std::string sdk = simulator ? "iphonesimulator" : "iphoneos";
    const auto sdk_path = env.output({"xcrun", "--sdk", sdk, "--show-sdk-path"});
    if (!sdk_path) {
        return fail("no iOS SDK found: `xcrun --sdk {} --show-sdk-path` failed; install Xcode (on macOS)", sdk);
    }
    out.sdk = *sdk_path;
    out.cmake_defines = {{"CMAKE_SYSTEM_NAME", "iOS"},
                         {"CMAKE_OSX_SYSROOT", sdk},
                         {"CMAKE_OSX_ARCHITECTURES", "arm64"},
                         {"CMAKE_OSX_DEPLOYMENT_TARGET", options.api.value_or("15.0")}};
    if (simulator) {
        out.runner = {"xcrun", "simctl", "spawn", "booted"};
        out.notes.emplace_back("`cx run` and `cx test` need a booted simulator (`xcrun simctl boot <device>`)");
    } else {
        out.notes.emplace_back("programs for devices need code signing; `cx run` can't run them (use the "
                               "`aarch64-apple-ios-sim` preset for the simulator)");
    }
    return out;
}

/// A bare-metal target: its compilers' prefix, CPU flags and QEMU machine.
struct BareMetal {
    std::string_view triple;
    /** `arm-none-eabi`, `riscv64-unknown-elf`, `xtensa-esp32-elf`. */
    std::string_view prefix;
    std::string_view processor;
    std::string_view flags;
    /** `qemu-system-<qemu>` with `-machine <machine>`; "" when QEMU has none. */
    std::string_view qemu;
    std::string_view machine;
};

constexpr std::array<BareMetal, 9> kBareMetal{{
    {"thumbv6m-none-eabi", "arm-none-eabi", "arm", "-mcpu=cortex-m0 -mthumb -mfloat-abi=soft", "arm", "microbit"},
    {"thumbv7m-none-eabi", "arm-none-eabi", "arm", "-mcpu=cortex-m3 -mthumb -mfloat-abi=soft", "arm", "lm3s6965evb"},
    {"thumbv7em-none-eabi", "arm-none-eabi", "arm", "-mcpu=cortex-m4 -mthumb -mfloat-abi=soft", "arm", "mps2-an386"},
    {"thumbv7em-none-eabihf", "arm-none-eabi", "arm", "-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16",
     "arm", "mps2-an386"},
    {"thumbv8m.main-none-eabi", "arm-none-eabi", "arm", "-mcpu=cortex-m33 -mthumb -mfloat-abi=soft", "arm",
     "mps2-an505"},
    {"thumbv8m.main-none-eabihf", "arm-none-eabi", "arm", "-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16",
     "arm", "mps2-an505"},
    {"riscv32imac-unknown-none-elf", "riscv64-unknown-elf", "riscv32", "-march=rv32imac -mabi=ilp32", "riscv32",
     "virt"},
    {"riscv64gc-unknown-none-elf", "riscv64-unknown-elf", "riscv64", "-march=rv64gc -mabi=lp64d -mcmodel=medany",
     "riscv64", "virt"},
    {"xtensa-esp32-none-elf", "xtensa-esp32-elf", "xtensa", "-mlongcalls", "", ""},
}};

Result<Settings> bare_metal(const BareMetal& target, const Environment& env) {
    Settings out;
    auto cc = env.program(std::format("{}-gcc", target.prefix));
    auto cxx = env.program(std::format("{}-g++", target.prefix));
    if ((!cc || !cxx) && env.managed) {
        auto managed = env.managed(target.prefix);
        if (!managed) {
            return forward_error(managed);
        }
        if (*managed) {
            cc = compilers::c_compiler(**managed);
            cxx = compilers::cxx_compiler(**managed);
        }
    }
    if (!cc || !cxx) {
        if (target.prefix == "xtensa-esp32-elf") {
            return fail("no `xtensa-esp32-elf-gcc` in PATH: install ESP-IDF's tools and run its `export.sh`, which "
                        "puts them in PATH");
        }
        return fail("no `{0}-gcc` and `{0}-g++` in PATH: install the {1} toolchain (on Debian and Ubuntu: the "
                    "`gcc-{0}` package{2}), or put its `bin/` in PATH",
                    target.prefix, target.prefix == "arm-none-eabi" ? "Arm GNU" : "RISC-V GNU",
                    target.prefix == "arm-none-eabi" ? " with `libnewlib-arm-none-eabi`" : "");
    }
    out.cc = *cc;
    out.cxx = *cxx;
    out.sdk = cc->parent_path().generic_string();
    // CMake's compiler checks link a program, which a bare-metal target can't without a linker script.
    std::string link = std::string{target.flags};
    const bool qemu = !target.qemu.empty();
    if (target.prefix != "xtensa-esp32-elf") {
        // newlib's system calls: semihosting under QEMU and debuggers, stubs otherwise.
        link += qemu ? " --specs=rdimon.specs" : " --specs=nosys.specs";
    }
    out.cmake_defines = {{"CMAKE_SYSTEM_NAME", "Generic"},
                         {"CMAKE_SYSTEM_PROCESSOR", std::string{target.processor}},
                         {"CMAKE_TRY_COMPILE_TARGET_TYPE", "STATIC_LIBRARY"},
                         {"CMAKE_C_FLAGS_INIT", std::string{target.flags}},
                         {"CMAKE_CXX_FLAGS_INIT", std::string{target.flags}},
                         {"CMAKE_ASM_FLAGS_INIT", std::string{target.flags}},
                         {"CMAKE_EXE_LINKER_FLAGS_INIT", link}};
    if (qemu) {
        std::vector<std::string> runner{std::format("qemu-system-{}", target.qemu),
                                        "-machine",
                                        std::string{target.machine},
                                        "-nographic",
                                        "-semihosting-config",
                                        "enable=on,target=native"};
        if (target.qemu != "arm") {
            runner.insert(runner.end(), {"-bios", "none"});
        }
        runner.emplace_back("-kernel");
        use_runner(out, env, std::move(runner),
                   "`cx run` and `cx test` run the programs on QEMU's emulated board; to flash a real one, set "
                   "`runner` to e.g. `[\"probe-rs\", \"run\", \"--chip\", \"<CHIP>\"]`");
    } else {
        out.notes.emplace_back("QEMU has no machine for this target, so there is no runner; set `runner` to your "
                               "flashing tool, e.g. `[\"espflash\", \"flash\", \"--monitor\"]`");
    }
    out.notes.emplace_back("bare-metal programs need a linker script and start-up code: `[target.'cfg(target_os = "
                           "\"none\")'.build]` in cx.toml (see `cx new --template embedded-cortex-m`)");
    return out;
}

} // namespace

const std::vector<Preset>& all() {
    static const std::vector<Preset> list{
        {"wasm32-unknown-emscripten", "WebAssembly for browsers and Node.js (Emscripten)",
         "`EMSDK`, `em-config` or "
         "`emcc`",
         "node"},
        {"wasm32-wasip1", "WebAssembly with WASI (wasi-sdk)", "`WASI_SDK_PATH`", "wasmtime"},
        {"aarch64-linux-android", "Android on 64-bit ARM (NDK)", "`ANDROID_NDK_HOME` or `ANDROID_NDK_ROOT`", "adb"},
        {"x86_64-linux-android", "Android on x86-64, e.g. the emulator (NDK)",
         "`ANDROID_NDK_HOME` or `ANDROID_NDK_ROOT`", "adb"},
        {"aarch64-apple-ios", "iOS devices (Xcode)", "`xcrun`", "none (needs signing)"},
        {"aarch64-apple-ios-sim", "the iOS simulator on Apple silicon (Xcode)", "`xcrun`", "xcrun simctl"},
        {"thumbv6m-none-eabi", "Cortex-M0/M0+ without an OS", "`arm-none-eabi-gcc`", "qemu-system-arm"},
        {"thumbv7m-none-eabi", "Cortex-M3 without an OS", "`arm-none-eabi-gcc`", "qemu-system-arm"},
        {"thumbv7em-none-eabi", "Cortex-M4/M7 without an OS (soft float)", "`arm-none-eabi-gcc`", "qemu-system-arm"},
        {"thumbv7em-none-eabihf", "Cortex-M4F/M7F without an OS", "`arm-none-eabi-gcc`", "qemu-system-arm"},
        {"thumbv8m.main-none-eabi", "Cortex-M33 without an OS (soft float)", "`arm-none-eabi-gcc`", "qemu-system-arm"},
        {"thumbv8m.main-none-eabihf", "Cortex-M33F without an OS", "`arm-none-eabi-gcc`", "qemu-system-arm"},
        {"riscv32imac-unknown-none-elf", "32-bit RISC-V without an OS", "`riscv64-unknown-elf-gcc`",
         "qemu-system-riscv32"},
        {"riscv64gc-unknown-none-elf", "64-bit RISC-V without an OS", "`riscv64-unknown-elf-gcc`",
         "qemu-system-riscv64"},
        {"xtensa-esp32-none-elf", "ESP32 without an OS (ESP-IDF's compiler)", "`xtensa-esp32-elf-gcc`",
         "none (flash it)"},
    };
    return list;
}

std::optional<Preset> find(std::string_view triple) {
    auto it = std::ranges::find(all(), triple, &Preset::triple);
    return it == all().end() ? std::nullopt : std::optional{*it};
}

Environment Environment::system(compilers::Fetch fetch) {
    Environment env;
    env.variable = [](std::string_view name) -> std::optional<std::string> {
        const char* value = std::getenv(std::string{name}.c_str());
        return value != nullptr && *value != '\0' ? std::optional<std::string>{value} : std::nullopt;
    };
    env.program = [](std::string_view name) { return process::find_program(std::string{name}); };
    env.output = [](const std::vector<std::string>& argv) -> std::optional<std::string> {
        if (!process::find_program(argv.front())) {
            return std::nullopt;
        }
        auto out = process::run(argv, {.capture_stdout = true, .silence_stderr = true});
        if (!out || !out->ok()) {
            return std::nullopt;
        }
        auto text = trimmed(out->stdout_text);
        return text.empty() ? std::nullopt : std::optional{text};
    };
    env.managed = [fetch](std::string_view target) { return compilers::resolve_cross(target, fetch); };
    auto self = process::current_executable();
    env.cx = self ? *self : path{"cx"};
    return env;
}

Result<Settings> settings(std::string_view triple, const Options& options, const Environment& env) {
    if (triple == "wasm32-unknown-emscripten") {
        return emscripten(env);
    }
    if (triple == "wasm32-wasip1") {
        return wasi(env);
    }
    if (triple == "aarch64-linux-android") {
        return android("arm64-v8a", options, env);
    }
    if (triple == "x86_64-linux-android") {
        return android("x86_64", options, env);
    }
    if (triple == "aarch64-apple-ios" || triple == "aarch64-apple-ios-sim") {
        return ios(triple.ends_with("-sim"), options, env);
    }
    if (const auto it = std::ranges::find(kBareMetal, triple, &BareMetal::triple); it != kBareMetal.end()) {
        return bare_metal(*it, env);
    }
    std::string names;
    for (const auto& p : all()) {
        names += (names.empty() ? "`" : ", `") + p.triple + "`";
    }
    return fail("cx has no preset for `{}` (presets: {}); write `[target.{}]` yourself, with `cmake-toolchain-file`, "
                "`runner` and `cmake-defines`",
                triple, names, triple);
}

std::string config_section(std::string_view triple, const Settings& s) {
    const auto key = triple.find('.') == std::string_view::npos ? std::string{triple} : toml::quote(triple);
    std::string out = std::format("\n# Written by `cx target add {}`{}. Edit it as you like.\n[target.{}]\n", triple,
                                  s.sdk.empty() ? std::string{} : std::format(" (SDK: {})", s.sdk), key);
    if (s.toolchain_file) {
        out += std::format("cmake-toolchain-file = {}\n", toml::quote(s.toolchain_file->generic_string()));
    }
    if (s.cc) {
        out += std::format("cc = {}\n", toml::quote(s.cc->generic_string()));
    }
    if (s.cxx) {
        out += std::format("cxx = {}\n", toml::quote(s.cxx->generic_string()));
    }
    if (!s.runner.empty()) {
        std::string list;
        for (const auto& word : s.runner) {
            list += (list.empty() ? "" : ", ") + toml::quote(word);
        }
        out += std::format("runner = [{}]\n", list);
    }
    if (!s.cmake_defines.empty()) {
        std::string table;
        for (const auto& [k, v] : s.cmake_defines) {
            table += (table.empty() ? "" : ", ") + std::format("{} = {}", k, toml::quote(v));
        }
        out += std::format("cmake-defines = {{ {} }}\n", table);
    }
    return out;
}

std::string shell_quote(std::string_view word) {
    const bool plain = !word.empty() && std::ranges::all_of(word, [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '/' || c == '=' || c == ':' ||
               c == ',' || c == '+';
    });
    if (plain) {
        return std::string{word};
    }
    std::string out = "'";
    for (char c : word) {
        out += c == '\'' ? std::string{"'\\''"} : std::string(1, c);
    }
    return out + "'";
}

Result<int> run_android(const path& adb, const path& program, const std::vector<std::string>& args) {
    if (!fs::is_regular_file(program)) {
        return fail("`{}` doesn't exist", program.string());
    }
    const auto remote = std::format("{}/{}", kAndroidDir, program.filename().string());
    const auto adb_cmd = [&](std::vector<std::string> rest) {
        rest.insert(rest.begin(), adb.string());
        return rest;
    };
    return process::run_checked(adb_cmd({"shell", "mkdir", "-p", std::string{kAndroidDir}}), {.stdout_to_stderr = true})
        .and_then([&](const process::Output&) {
            return process::run_checked(adb_cmd({"push", program.string(), remote}), {.stdout_to_stderr = true});
        })
        .transform_error(context("failed to copy the program to the device with `adb`; is a device or emulator "
                                 "connected (`adb devices`)?"))
        .and_then([&](const process::Output&) -> Result<int> {
            std::string command =
                std::format("cd {} && chmod 755 {} && {}", kAndroidDir, shell_quote(remote), shell_quote(remote));
            for (const auto& arg : args) {
                command += " " + shell_quote(arg);
            }
            // `adb shell` passes the program's exit code through (Android 7 and newer).
            auto ran = process::run(adb_cmd({"shell", command}));
            (void)process::run(adb_cmd({"shell", "rm", "-f", remote}),
                               {.capture_stdout = true, .silence_stderr = true});
            return std::move(ran).transform([](const process::Output& out) { return out.exit_code; });
        });
}

} // namespace cx::presets
