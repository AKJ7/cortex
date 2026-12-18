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
 * std_module.hpp. ctest still runs the tests, from a `CTestTestfile.cmake` cx writes.
 */
#pragma once

#include "cx/buildsys/std_module.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/profile.hpp"
#include "cx/resolve/resolver.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
    /** `build.artifact-cache`. */
    bool artifact_cache = false;
    /** `build.artifact-store`. */
    bool artifact_store = false;
    /** Firmware settings (`[target.<...>.build]`) apply. */
    bool firmware = false;
};

/**
 * @brief Why a build can't use the Ninja backend.
 *
 * Plain CMake, system, vcpkg, Conan, xmake, configure and SCons dependencies, `build.cmake`,
 * `[[generate]]`, build-dependencies, test cases (`[test] framework`), precompiled headers,
 * unity builds, coverage and fuzzing, the artifact cache and store, `cx install --lib`, CMake
 * toolchain files and values, firmware settings, and Windows.
 *
 * @param resolution The resolved graph
 * @param layouts Every package's layout
 * @param profile The profile
 * @param toolchain The toolchain
 * @param request The rest of the build's settings
 * @return The first reason, or nullopt when the Ninja backend can build it
 */
std::optional<std::string> unsupported(const Resolution& resolution,
                                       const std::map<std::string, PackageLayout>& layouts, const Profile& profile,
                                       const Toolchain& toolchain, const Request& request);

/**
 * @brief Why a compiler can't be used by the Ninja backend (only GCC and Clang can).
 *
 * @param compiler The compiler, as std_module::probe() describes it
 * @return The reason, or nullopt
 */
std::optional<std::string> unsupported_compiler(const std_module::Compiler& compiler);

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
     * `-arch <apple_arch>` for Clang, as CMake adds it on its own on an Apple Silicon host
     * (its default `CMAKE_OSX_ARCHITECTURES`); "" for none.
     */
    std::string apple_arch = {};
    /** `--deny-warnings` (`CX_DENY_WARNINGS`): the members' warnings are errors. */
    bool deny_warnings = false;
};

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
 * @brief Writes the build of a resolution as Ninja.
 *
 * @param resolution The resolved graph
 * @param layouts Every package's layout (build_model::scan_layouts())
 * @param settings The compilers and the rest of the build
 * @return The files, or an error for a package cx can't build (or a module that nothing provides)
 */
Result<Output> generate(const Resolution& resolution, const std::map<std::string, PackageLayout>& layouts,
                        const Settings& settings);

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
 * @return The header's text (the same for GCC and Clang on every platform)
 */
std::string export_header(std::string_view id, std::string_view define_symbol);

/**
 * @brief Quotes a word for the POSIX shell Ninja runs commands with.
 *
 * @param word An argument
 * @return The word, in single quotes unless it is plainly safe
 */
std::string shell_quote(std::string_view word);

} // namespace cx::ninja_gen
