/**
 * @file ninja_gen.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The Ninja backend: `build.ninja`, `compile_commands.json` and the test list for a
 *        graph of cx packages, written by cx without CMake.
 *
 * `build.backend = "ninja"` (or "auto", when the whole graph is cx packages) skips CMake's
 * configure step: cx writes the compile and link commands itself, from the same model as
 * `cmake_gen` (build_model.hpp, the profile, the toolchain), into `target/<profile>/cx-ninja/`.
 * Targets, outputs in `target/<profile>/`, features and profiles are the same as with CMake.
 * C++20 modules are found by reading the sources' `module` and `import` declarations each time
 * cx writes the file, so no dyndep step is needed; `import std` uses the BMIs of
 * std_module.hpp. ctest still runs the tests, from a `CTestTestfile.cmake` cx writes (test
 * cases through the same `cx_test_cases.cmake` script as CMake's). `[[generate]]` steps and
 * build-dependencies' programs, precompiled headers and unity builds are written the way
 * CMake's Ninja generator writes them, with the same file names below `CMakeFiles/<target>.dir/`.
 */
#pragma once

#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/cmake_external.hpp"
#include "cx/buildsys/firmware.hpp"
#include "cx/buildsys/std_module.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/formats/json.hpp"
#include "cx/project/cfg.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/profile.hpp"
#include "cx/resolve/resolver.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace cx::ninja_gen {

/** @brief The build backend `build.backend` asks for. */
enum class Backend { CMake, Ninja, Auto };

/**
 * @brief Parses a `build.backend` value.
 *
 * @param text "cmake", "ninja" or "auto"
 * @return The backend, or an error that lists the values
 */
Result<Backend> parse_backend(std::string_view text);

/** @brief Where the Ninja backend's build tree goes inside `target/<profile>/`. */
inline constexpr std::string_view kBuildDir = "cx-ninja";

/** @brief The file `cx install` reads in a Ninja build tree: component, file and destination per line. */
inline constexpr std::string_view kInstallList = "cx-install.txt";

/** @brief What a build asks for besides the graph, for unsupported(). */
struct Request {
    /** `cx install --lib`. */
    bool install_lib = false;
};

/**
 * @brief Why a build can't use the Ninja backend.
 *
 * The plan's own reasons (GPU and SYCL code, `build.cmake`, module units with `lib.kind =
 * "both"`), then `cx install --lib`. Compilers have their own: unsupported_compiler() and
 * unsupported_with().
 *
 * @param plan The build plan
 * @param request The rest of the build's settings
 * @return The first reason, or nullopt when the Ninja backend can build it
 */
std::optional<std::string> unsupported(const build_model::Plan& plan, const Request& request);

/**
 * @brief Why a compiler can't be used by the Ninja backend (only GCC and Clang can).
 *
 * @param compiler The compiler, as std_module::probe() describes it
 * @return The reason, or nullopt
 */
std::optional<std::string> unsupported_compiler(const std_module::Compiler& compiler);

/**
 * @brief What a target's `cmake-defines` change in the commands, as CMake would apply them.
 *
 * Managed cross targets and presets set a few CMake variables that only add flags or mark the
 * build as cross-compiled; the Ninja backend applies those itself.
 */
struct TargetFlags {
    /** `CMAKE_SYSTEM_NAME` is set: CMake's `CMAKE_CROSSCOMPILING` (test programs run through the runner). */
    bool cross = false;
    /** `CMAKE_<LANG>_COMPILER_TARGET`: Clang's `--target=`, compiling and linking. */
    std::string compiler_target = {};
    /** `CMAKE_C_FLAGS_INIT` and `CMAKE_CXX_FLAGS_INIT`: first in every compile and link of the language. */
    std::map<Language, std::vector<std::string>> flags_init = {};
    /** `CMAKE_EXE_LINKER_FLAGS_INIT`. */
    std::vector<std::string> exe_linker_flags_init = {};
    /** `CMAKE_SHARED_LINKER_FLAGS_INIT`. */
    std::vector<std::string> shared_linker_flags_init = {};
};

/**
 * @brief Translates a target's `cmake-defines` for the Ninja backend.
 *
 * Only variables whose whole effect cx knows are translated: `CMAKE_SYSTEM_NAME` (the host's
 * system only), `CMAKE_SYSTEM_PROCESSOR`, `CMAKE_TRY_COMPILE_TARGET_TYPE`,
 * `CMAKE_<LANG>_COMPILER_TARGET`, `CMAKE_<LANG>_FLAGS_INIT` and `CMAKE_<EXE|SHARED>_LINKER_FLAGS_INIT`.
 *
 * @param defines The target's `cmake-defines`
 * @return The flags, or the reason the Ninja backend can't apply them
 */
std::variant<TargetFlags, std::string> target_flags(const std::map<std::string, std::string>& defines);

/**
 * @brief Why a build can't use a compiler with the Ninja backend: fuzzing without Clang; with
 *        MSVC, sanitizers other than AddressSanitizer, coverage, or no developer environment.
 *
 * CMake reports these with what to use instead, so the build falls back to it.
 *
 * @param profile The profile
 * @param compiler The C++ compiler, as std_module::probe() describes it
 * @return The reason, or nullopt
 */
std::optional<std::string> unsupported_with(const Profile& profile, const std_module::Compiler& compiler);

/**
 * @brief Why the Ninja backend can't build a plan for a target platform: DLLs with MinGW.
 *
 * @param plan The build plan
 * @param platform The platform built for
 * @return The reason, or nullopt
 */
std::optional<std::string> unsupported_for(const build_model::Plan& plan, const cfg::Platform& platform);

/**
 * @brief Why a compiler can't build C++20 modules with the Ninja backend.
 *
 * The same compilers as the CMake backend: GCC 14, Clang 16 and MSVC 19.34 or newer, never
 * AppleClang. CMake's error says what to use instead, so the build falls back to it.
 *
 * @param compiler The C++ compiler, as std_module::probe() describes it
 * @return The reason, or nullopt
 */
std::optional<std::string> unsupported_modules(const std_module::Compiler& compiler);

/** @brief Everything about a build that `generate` needs besides the graph. */
struct Settings {
    Profile profile;
    /** `target/<profile>/cx-ninja`. */
    std::filesystem::path build_dir;
    /** `target/<profile>` (or `target/<triple>/<profile>`). */
    std::filesystem::path output_dir;
    std_module::Compiler cxx;
    /** The C compiler, when there are C sources. */
    std::optional<std_module::Compiler> cc = std::nullopt;
    /** The archiver (`gcc-ar`/`llvm-ar` with LTO). */
    std::filesystem::path ar;
    /** `build.compiler-cache`'s program, or "". */
    std::string launcher = {};
    std::optional<std::filesystem::path> sysroot = std::nullopt;
    /** Runs test programs (`[target.<triple>] runner`). */
    std::vector<std::string> runner = {};
    /** Link executables statically (musl targets). */
    bool static_link = false;
    /** Colored diagnostics. */
    bool color = false;
    /** `--timings=trace`: Clang's `-ftime-trace` for the members. */
    bool time_trace = false;
    /** Reproducible output: `-ffile-prefix-map` values. */
    std::vector<std::string> prefix_maps = {};
    /** `import std`: the cached BMIs and objects. */
    std::optional<std_module::Built> std_module = std::nullopt;
    /** The standard `std_module` was built for. */
    int std_standard = 0;
    /** macOS naming: `.dylib`, `@loader_path`. */
    bool apple = false;
    /**
     * Windows: `.exe`, `.lib`, `.dll` with import libraries, DLLs copied next to programs, and
     * commands quoted for Windows (Ninja runs them without a shell).
     */
    bool windows = false;
    /** MSVC's `link.exe` (nullopt: next to cl). */
    std::optional<std::filesystem::path> linker = std::nullopt;
    /** `[target.<...>.build]`: freestanding code, the members' linker script and raw images. */
    firmware::Settings firmware = {};
    /**
     * What CMake made of a toolchain file or `cmake-defines` target_flags() can't translate: its
     * flags replace the backend's own initial, build-type, global and link flags.
     */
    std::optional<cmake_external::Toolchain> cmake_toolchain = std::nullopt;
    /** The CUDA and HIP compilers and flags, as CMake found them. */
    std::map<std::string, cmake_external::Toolchain::Gpu> gpu = {};
    /** A cross build's build-dependency programs, built for the host: `<package>/<binary>` to program. */
    std::map<std::string, std::filesystem::path> host_tools = {};
    /** `objcopy` for `binary-formats` (the cross compiler's, or `llvm-objcopy`). */
    std::optional<std::filesystem::path> objcopy = std::nullopt;
    /**
     * `-arch <apple_arch>` for Clang, as CMake adds it on its own on an Apple Silicon host
     * (its default `CMAKE_OSX_ARCHITECTURES`); "" for none.
     */
    std::string apple_arch = {};
    /** `--deny-warnings` (`CX_DENY_WARNINGS`): the members' warnings are errors. */
    bool deny_warnings = false;
    /** The target's `cmake-defines`, translated (target_flags()). */
    TargetFlags target = {};
    /** `build.artifact-cache`: `<cache>/artifacts`, where dependencies' libraries are reused from; nullopt: off. */
    std::optional<std::filesystem::path> artifact_cache = std::nullopt;
    /** Plain CMake dependencies: what their users get (cmake_external::read()). */
    std::map<std::string, cmake_external::Usage> external_packages = {};
    /** The build tree of the plain CMake dependencies; the libraries below it are what `cmake_build` makes. */
    std::filesystem::path cmake_build_dir = {};
    /** What builds the probes CMake has something to build for (`ninja -C <dir> <probes>`, or
     * `cmake --build`), run before anything links them; empty when there is nothing to build. */
    std::vector<std::string> cmake_build = {};
    /** compile_commands.json entries of the plain CMake dependencies, added to the build's. */
    std::vector<json::Value> cmake_commands = {};
    /**
     * `build.module-scan = "p1689"`: modules come from the compilers' P1689 scans and a dyndep
     * file `cx __ninja-dyndep` (this program, `cx_program`) collates while Ninja runs.
     */
    bool p1689 = false;
    std::filesystem::path cx_program = {};
    /** Clang's `clang-scan-deps`, for P1689 scans. */
    std::optional<std::filesystem::path> scan_deps = std::nullopt;
};

/**
 * @brief The toolchain part of the Ninja backend's artifact-cache keys.
 *
 * Everything that changes compiled code besides the package's own inputs (the plan's identity):
 * the compilers (kind, version, path), the build type, sanitizers, LTO, the sysroot, the target's
 * compiler target and initial flags, the Apple architecture and a reproducible build's path maps.
 *
 * @param settings The build's settings
 * @return The text hashed into every key
 */
std::string toolchain_identity(const Settings& settings);

/** @brief The files the Ninja backend writes into its build tree. */
struct Output {
    std::string build_ninja;
    std::string compile_commands;
    std::string ctest_file;
    std::string install_list;
    /** Other files (export headers, GCC's module mapper), by absolute path. */
    std::vector<std::pair<std::filesystem::path, std::string>> files;
};

/**
 * @brief Writes a build plan as Ninja.
 *
 * @param plan The build plan (build_model::plan())
 * @param settings The compilers and the rest of the build
 * @return The files, or an error for a generator whose program is missing or a module that nothing provides
 */
Result<Output> generate(const build_model::Plan& plan, const Settings& settings);

/** @brief What `cx __ninja-dyndep` collates. */
struct CollateOptions {
    /** The dyndep file to write. */
    std::filesystem::path dyndep;
    /** Where BMIs go: `<module>.pcm` (GCC: `.gcm`, `:` as `-`). */
    std::filesystem::path bmi_dir;
    /** GCC's module mapper files instead of Clang's `-fmodule-file=` response files. */
    bool gcc = false;
    /** MSVC's response files (`/reference`, `/ifcOutput`) and `.ifc` BMIs. */
    bool msvc = false;
    /** Modules provided outside the build (`import std`), and their BMIs. */
    std::vector<std::pair<std::string, std::filesystem::path>> prebuilt;
    /** The scans (P1689 `.ddi` files), one per object. */
    std::vector<std::filesystem::path> scans;
};

/**
 * @brief Collates P1689 scans into a Ninja dyndep file and a module map per object.
 *
 * Each object's map (`<object>.modmap`) names the BMIs of the modules it imports, directly or
 * through other modules, and the one it provides; files are only rewritten when they change, so
 * Ninja's `restat` leaves unaffected objects alone.
 *
 * @param options What to collate
 * @return Nothing, or an error for a module nothing provides, one provided twice, or a header unit
 */
Result<void> collate(const CollateOptions& options);

/**
 * @brief Stores a built library in the artifact cache, as the Ninja backend's Windows rule does.
 *
 * Written into `<dir>.tmp` and renamed, so a half-written entry is never used.
 *
 * @param dir The entry (`<cache>/artifacts/<name>-<key>`)
 * @param name The package's name
 * @param library The static library
 * @param header Its export header
 * @return Nothing, or an error from copying
 */
Result<void> store_artifact(const std::filesystem::path& dir, const std::string& name,
                            const std::filesystem::path& library, const std::filesystem::path& header);

/**
 * @brief Copies a file (a DLL next to a program), for the Ninja backend's Windows rule.
 *
 * @param from The file
 * @param to Where it goes
 * @return Nothing, or an error from reading or writing
 */
Result<void> copy_file(const std::filesystem::path& from, const std::filesystem::path& to);

/** @brief What a C++ source's module declarations say. */
struct ModuleInfo {
    /** The module (or `module:partition`) a module unit provides: `export module x;`, `module x:part;`. */
    std::optional<std::string> provides;
    /** Whether it is an interface unit (`export module`). */
    bool interface = false;
    /** The modules it imports, an implementation unit's own module included. */
    std::vector<std::string> imports;
    /** `import <header>;` or `import "header";`, which cx can't build. */
    std::vector<std::string> header_units;
};

/**
 * @brief Reads a C++ source's `module` and `import` declarations.
 *
 * Comments, string literals and preprocessor lines are skipped; declarations inside
 * `#if` are read as if the condition held.
 *
 * @param text The source
 * @return What it provides and imports
 */
ModuleInfo scan_modules(std::string_view text);

/**
 * @brief The `<name>/export.h(pp)` header of a library, as CMake's `generate_export_header` writes it.
 *
 * @param id The package's identifier (`my_lib`): the macros are `<ID>_EXPORT`, `<ID>_STATIC_DEFINE`, ...
 * @param define_symbol The macro defined while the shared library is built (`cx_my_lib_EXPORTS`)
 * @param msvc MSVC's form (`__declspec(dllexport)`), instead of GCC's and Clang's visibility attributes
 * @return The header's text
 */
std::string export_header(std::string_view id, std::string_view define_symbol, bool msvc = false);

/**
 * @brief Quotes a word for the POSIX shell Ninja runs commands with.
 *
 * @param word An argument
 * @return The word, in single quotes unless it is plainly safe
 */
std::string shell_quote(std::string_view word);

} // namespace cx::ninja_gen
