/**
 * @file target_preset.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The WebAssembly, Android and iOS presets and the Android runner (roadmap 56).
 */
#include "cx/buildsys/target_preset.hpp"

#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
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
    };
    return list;
}

std::optional<Preset> find(std::string_view triple) {
    auto it = std::ranges::find(all(), triple, &Preset::triple);
    return it == all().end() ? std::nullopt : std::optional{*it};
}

Environment Environment::system() {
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
