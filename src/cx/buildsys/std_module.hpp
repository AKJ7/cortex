/**
 * @file std_module.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `import std`: finding the standard library's module sources, the module's identity,
 *        and the BMIs cx builds once per identity in `<cache>/std-modules/`.
 *
 * cx finds the compiler's module sources itself (libc++'s and libstdc++'s
 * `*.modules.json`, MSVC's `modules/std.ixx`), so CMake's experimental `import std`
 * support is never needed. Clang reads a BMI built elsewhere, so cx compiles `std` (and
 * `std.compat`) once per identity and every project with the same compiler, standard and
 * BMI-relevant flags reuses it. GCC and MSVC only read BMIs through the module mapper the
 * build tool writes, so with CMake they build the module in the build tree from the sources
 * cx found; the Ninja backend writes the mapper itself and uses the cached BMIs for GCC too.
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::std_module {

/** @brief What kind of compiler a C++ compiler is. */
enum class Kind { Gcc, Clang, AppleClang, Msvc, Other };

/** @brief The C++ standard library a compiler uses. */
enum class Library { Libstdcxx, Libcxx, MsvcStl, Unknown };

/**
 * @brief The name of a standard library, as messages write it ("libstdc++", "libc++", ...).
 *
 * @param library The library
 * @return Its name
 */
std::string_view name(Library library);

/** @brief A C++ compiler, as its predefined macros describe it. */
struct Compiler {
    std::filesystem::path program = {};
    Kind kind = Kind::Other;
    /** "15.2.0", "21.1.8", or for MSVC `_MSC_FULL_VER` as "19.44.35207". */
    std::string version = {};
    Library library = Library::Unknown;
    /** libstdc++'s `_GLIBCXX_RELEASE` (its GCC major version), 0 otherwise. */
    int library_release = 0;

    /** "GCC 15.2.0 with libstdc++ 15", "Clang 21.1.8 with libc++". */
    [[nodiscard]] std::string describe() const;
};

/**
 * @brief Turns what `cl` or `clang-cl` made of the probe file into the macros parse_predefines() reads.
 *
 * `cl` can't print its macros, so the probe has a line `cx_<name> = "<value>"` for each it needs.
 *
 * @param preprocessed The preprocessed probe file
 * @return `#define` lines; clang-cl's have Clang's macros besides MSVC's
 */
std::string msvc_macros(std::string_view preprocessed);

/**
 * @brief Reads a compiler's kind, version and standard library from its predefined macros.
 *
 * @param macros The output of `<cxx> -dM -E` on a file that includes `<version>`
 * @return The compiler (without `program`)
 */
Compiler parse_predefines(std::string_view macros);

/**
 * @brief Asks a compiler what it is (once per program and flags in a run).
 *
 * With `cache_dir`, the answer is also kept there across runs, as CMake keeps a compiler's
 * identification in its build tree: it is used again while the program (symbolic links resolved)
 * has the same path, size and modification time. `cx clean` removes it.
 *
 * @param cxx The C++ compiler
 * @param flags Flags that change the library, e.g. `-stdlib=libc++`
 * @param cache_dir Where to keep the answer between runs, or nothing to always ask
 * @return The compiler, or an error if it doesn't run
 */
Result<Compiler> probe(const std::filesystem::path& cxx, const std::vector<std::string>& flags = {},
                       const std::optional<std::filesystem::path>& cache_dir = std::nullopt);

/**
 * @brief Checks that `import std` works with a compiler.
 *
 * Clang 18 or newer with libc++, Clang 19 or newer or GCC 15 or newer with libstdc++ 15 or
 * newer, MSVC 19.35 (Visual Studio 17.5) or newer.
 *
 * @param compiler The compiler
 * @return Nothing, or an error that names the versions that work and how to choose one
 */
Result<void> check_supported(const Compiler& compiler);

/** @brief One module of the standard library: `std` or `std.compat`. */
struct Module {
    std::string name;
    std::filesystem::path source;
    /** Include directories its source needs (libc++'s `local-arguments`). */
    std::vector<std::filesystem::path> include_dirs = {};
};

/**
 * @brief Reads `libc++.modules.json` or `libstdc++.modules.json`.
 *
 * @param text The file's contents
 * @param file Where it is (its `source-path`s are relative to its directory)
 * @return The modules, `std` first, or an error if it lists no `std`
 */
Result<std::vector<Module>> parse_modules_json(std::string_view text, const std::filesystem::path& file);

/**
 * @brief Finds the standard library's module sources for a compiler.
 *
 * @param compiler The compiler
 * @param flags The flags it compiles with (`-stdlib=` matters)
 * @return The modules, or an error that says what is missing (e.g. the libc++ module files)
 */
Result<std::vector<Module>> find_sources(const Compiler& compiler, const std::vector<std::string>& flags);

/**
 * @brief The flags that change a standard library BMI or its object file.
 *
 * Sanitizers, exceptions, RTTI, the target and sysroot, `-m` machine flags, the library's
 * own macros (`_GLIBCXX_ASSERTIONS`, `_LIBCPP_HARDENING_MODE`, ...), `-stdlib=`, MSVC's
 * runtime (`/MD`, `/MT`). Optimization, debug info and warnings don't matter.
 *
 * @param flags A compile command's flags
 * @return The flags that matter, in their order (a flag's separate value stays with it)
 */
std::vector<std::string> identity_flags(const std::vector<std::string>& flags);

/** @brief What a BMI is built for. */
struct Request {
    Compiler compiler;
    /** The C++ standard, e.g. 23. */
    int standard = 23;
    /** The build's flags; only identity_flags() of them are used. */
    std::vector<std::string> flags = {};
};

/**
 * @brief The identity of a request: the name of its directory in `<cache>/std-modules/`.
 *
 * @param request The compiler, standard and flags
 * @param modules The module sources
 * @return 16 hex digits
 */
std::string identity(const Request& request, const std::vector<Module>& modules);

/**
 * @brief The command that compiles one module of the standard library.
 *
 * With GCC, the BMI's place comes from a module mapper file, `<object>.map`, which the
 * caller writes first (gcc_mapper() of `earlier` plus this module and `bmi`).
 *
 * @param request The compiler, standard and flags
 * @param module The module
 * @param bmi Where the BMI goes
 * @param object Where the object file goes
 * @param earlier The modules built before it, by name and BMI (`std.compat` imports `std`)
 * @return The argv
 */
std::vector<std::string> compile_command(const Request& request, const Module& module, const std::filesystem::path& bmi,
                                         const std::filesystem::path& object,
                                         const std::vector<std::pair<std::string, std::filesystem::path>>& earlier);

/**
 * @brief The text of a GCC module mapper file that names every BMI.
 *
 * @param bmis Module names and their BMIs
 * @return Lines of `<name> <path>`
 */
std::string gcc_mapper(const std::vector<std::pair<std::string, std::filesystem::path>>& bmis);

/** @brief A standard library module built in the cache. */
struct Built {
    std::string identity;
    std::filesystem::path dir;
    /** Module names and their BMIs, `std` first. */
    std::vector<std::pair<std::string, std::filesystem::path>> bmis;
    /** The objects to link. */
    std::vector<std::filesystem::path> objects;
    /** Whether this run compiled it. */
    bool fresh = false;
};

/**
 * @brief Where the BMIs are cached: `<cache>/std-modules`.
 *
 * @return The directory, or an error if there is no cache directory
 */
Result<std::filesystem::path> cache_root();

/**
 * @brief Builds the standard library modules for a request, unless they are cached.
 *
 * @param request The compiler, standard and flags
 * @param modules The module sources (from find_sources())
 * @return The BMIs and objects, or the compiler's error
 */
Result<Built> ensure(const Request& request, const std::vector<Module>& modules);

/**
 * @brief How a CMake build gets the module: cx's cached BMI, or CMake builds it from the sources.
 *
 * @param compiler The compiler
 * @param cross Whether the build uses a CMake toolchain file or CMake values whose flags cx doesn't see
 * @return True when the cached BMI is used (Clang, not cross-compiling with CMake's flags)
 */
bool cmake_uses_cache(const Compiler& compiler, bool cross);

/**
 * @brief The `-D` arguments that tell the generated CMake where `std` comes from.
 *
 * @param request The compiler, standard and flags
 * @param modules The module sources
 * @param built The cached BMIs, when cmake_uses_cache()
 * @return `CX_STD_MODULE` ("cached" or "sources"), `CX_STD_STANDARD`, `CX_STD_IDENTITY`, and the BMIs and
 *         objects or the sources
 */
std::vector<std::string> cmake_args(const Request& request, const std::vector<Module>& modules,
                                    const std::optional<Built>& built);

} // namespace cx::std_module
