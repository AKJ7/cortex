/**
 * @file toolchain.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Resolves `[toolchain]` and `[target.<triple>]`, field by field, into a `Toolchain`.
 */
#include "cx/buildsys/toolchain.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/buildsys/msvc.hpp"
#include "cx/project/cfg.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <cstdlib>
#include <format>
#include <initializer_list>
#include <system_error>

namespace cx {
namespace {

/// Marks the managed release a configured compiler belongs to as used, so `cx cache gc` keeps it: the
/// bare-metal presets write its path into `.cx/config.toml`.
void touch_managed(const std::filesystem::path& compiler) {
    const auto root = compilers::toolchains_dir();
    if (root && compiler.parent_path().filename() == "bin" &&
        compiler.parent_path().parent_path().parent_path() == *root) {
        cache::touch(compiler.parent_path().parent_path());
    }
}

Result<std::filesystem::path> find_compiler(const std::string& name, std::string_view key) {
    if (auto found = process::find_program(name)) {
        touch_managed(*found);
        return *found;
    }
    return fail("the compiler `{}` (`{}`) was not found in PATH; install it, or change `{}` in cx.toml or "
                "`.cx/config.toml`",
                name, key, key);
}

/// `--target <triple>` with cx's managed toolchains: a cross GCC release for the triple, or
/// with Clang (musl targets only) the managed Clang and the triple's sysroot.
Result<Toolchain> use_managed_cross(Toolchain out, const compilers::ManagedTarget& target, compilers::Fetch fetch,
                                    const std::string& origin) {
    const auto& triple = target.triple;
    if (!out.compiler.managed()) {
        return fail("`--target {0}` has no `[target.{0}]` section, so it needs cx's managed toolchains: set "
                    "`[toolchain] compiler = \"gcc@15\"`{1}, or add `[target.{0}]` with your own `cc` and `cxx` to "
                    "cx.toml or `.cx/config.toml`",
                    triple, target.musl ? " (or \"clang@22\")" : "");
    }
    out.cmake_defines.try_emplace("CMAKE_SYSTEM_NAME", "Linux");
    out.cmake_defines.try_emplace("CMAKE_SYSTEM_PROCESSOR", target.processor);
    if (out.compiler.family == compilers::Family::Gcc) {
        auto release = compilers::resolve(out.compiler, fetch, origin, triple);
        if (!release) {
            return forward_error(release);
        }
        if (*release) {
            out.cc = out.cc.value_or(compilers::c_compiler(**release));
            out.cxx = out.cxx.value_or(compilers::cxx_compiler(**release));
            out.cc_key = out.cxx_key = "toolchain.compiler";
            out.managed = std::move(*release);
        }
        return out;
    }
    if (!target.musl) {
        return fail("Clang cross-compiles to `{0}` only with a sysroot, and cx manages sysroots for musl targets; set "
                    "`[toolchain] compiler = \"gcc@15\"`, or add `[target.{0}]` with `sysroot`",
                    triple);
    }
    auto release = compilers::resolve(out.compiler, fetch, origin);
    if (!release) {
        return forward_error(release);
    }
    auto sysroot = compilers::resolve_sysroot(triple, fetch, std::format("`--target {}`", triple));
    if (!sysroot) {
        return forward_error(sysroot);
    }
    if (*release) {
        out.cc = out.cc.value_or(compilers::c_compiler(**release));
        out.cxx = out.cxx.value_or(compilers::cxx_compiler(**release));
        out.cc_key = out.cxx_key = "toolchain.compiler";
        out.managed = std::move(*release);
    }
    if (*sysroot) {
        out.sysroot = (*sysroot)->dir;
    }
    // Clang targets the triple itself; LLVM's lld links for it.
    out.cmake_defines.try_emplace("CMAKE_C_COMPILER_TARGET", triple);
    out.cmake_defines.try_emplace("CMAKE_CXX_COMPILER_TARGET", triple);
    out.cmake_defines.try_emplace("CMAKE_EXE_LINKER_FLAGS_INIT", "-fuse-ld=lld");
    return out;
}

/// `--target <arch>-w64-mingw32` without compilers of the user's own: the MinGW-w64 GCC (or
/// llvm-mingw's Clang) in PATH, whose programs carry the triple.
Result<Toolchain> use_mingw(Toolchain out, const std::string& triple, const std::string& processor) {
    const auto find = [&](std::string_view gcc, std::string_view clang) {
        auto found = process::find_program(std::format("{}-{}", triple, gcc));
        return found ? found : process::find_program(std::format("{}-{}", triple, clang));
    };
    if (!out.cc) {
        out.cc = find("gcc", "clang");
        out.cc_key = "--target";
    }
    if (!out.cxx) {
        out.cxx = find("g++", "clang++");
        out.cxx_key = "--target";
    }
    if (!out.cc || !out.cxx) {
        return fail("`--target {0}` needs MinGW-w64, but `{0}-{1}` was not found in PATH; install it (Debian and "
                    "Ubuntu: `g++-mingw-w64`, Fedora: `mingw64-gcc-c++`, Arch: `mingw-w64-gcc`, Homebrew: "
                    "`mingw-w64`, or llvm-mingw), or add `[target.{0}]` with your own `cc` and `cxx` to cx.toml or "
                    "`.cx/config.toml`",
                    triple, out.cc ? "g++" : "gcc");
    }
    // On Windows itself (MSYS2), CMake would take a set system name for a cross build.
    if (cfg::host().os != "windows") {
        out.cmake_defines.try_emplace("CMAKE_SYSTEM_NAME", "Windows");
        out.cmake_defines.try_emplace("CMAKE_SYSTEM_PROCESSOR", processor);
    }
    if (const auto windres = process::find_program(triple + "-windres")) {
        out.cmake_defines.try_emplace("CMAKE_RC_COMPILER", windres->generic_string());
    }
    return out;
}

#ifndef _WIN32
std::optional<std::filesystem::path> first_program(std::initializer_list<std::string> names) {
    for (const auto& name : names) {
        if (auto found = process::find_program(name)) {
            return found;
        }
    }
    return std::nullopt;
}
#endif

} // namespace

std::vector<std::string> Toolchain::cmake_args() const {
    std::vector<std::string> out;
    if (cc) {
        out.push_back("-DCMAKE_C_COMPILER=" + cc->generic_string());
    }
    if (cxx) {
        out.push_back("-DCMAKE_CXX_COMPILER=" + cxx->generic_string());
    }
    if (toolchain_file) {
        out.push_back("-DCMAKE_TOOLCHAIN_FILE=" + toolchain_file->generic_string());
    }
    if (sysroot) {
        out.push_back("-DCMAKE_SYSROOT=" + sysroot->generic_string());
    }
    for (const auto& [key, value] : cmake_defines) {
        out.push_back(std::format("-D{}={}", key, value));
    }
    // ctest runs test programs through it; `cx run` prepends it itself.
    std::string emulator;
    for (const auto& arg : runner) {
        emulator += (emulator.empty() ? "" : ";") + arg;
    }
    out.push_back("-DCMAKE_CROSSCOMPILING_EMULATOR=" + emulator);
    out.push_back("-DCX_MIN_COMPILER_VERSION=" + min_version.value_or(""));
    out.push_back(std::format("-DCX_STATIC={}", static_link ? "ON" : "OFF"));
    return out;
}

std::filesystem::path Toolchain::output_dir(const std::filesystem::path& target_dir, std::string_view profile) const {
    return triple ? target_dir / *triple / profile : target_dir / profile;
}

std::optional<std::filesystem::path> default_cxx_compiler() {
#ifdef _WIN32
    return msvc::default_compiler(true, process::find_program);
#else
    return first_program({"c++", "g++", "clang++"});
#endif
}

std::optional<std::filesystem::path> default_c_compiler() {
#ifdef _WIN32
    return msvc::default_compiler(false, process::find_program);
#else
    return first_program({"cc", "gcc", "clang"});
#endif
}

Result<Toolchain> resolve_toolchain(const Manifest& root, const config::Config& config,
                                    const std::optional<std::string>& triple, compilers::Fetch fetch) {
    Toolchain out;
    // cx.toml first, then the configuration files on top, field by field. `compiler`
    // sets both compilers, so a file that sets it replaces the `cc`/`cxx` below it.
    auto cc = root.toolchain.cc;
    auto cxx = root.toolchain.cxx;
    auto compiler = root.toolchain.compiler;
    std::string compiler_origin = root.toolchain.compiler ? "`toolchain.compiler` in cx.toml" : "";
    out.min_version = config.toolchain.min_version ? config.toolchain.min_version : root.toolchain.min_version;
    if (config.toolchain.compiler) {
        compiler = config.toolchain.compiler;
        compiler_origin = std::format("`toolchain.compiler` in {}", config.toolchain.compiler_origin);
        cc.reset();
        cxx.reset();
    }
    if (config.toolchain.cc) {
        cc = config.toolchain.cc;
    }
    if (config.toolchain.cxx) {
        cxx = config.toolchain.cxx;
    }
    std::string cc_key = "toolchain.cc";
    std::string cxx_key = "toolchain.cxx";
    // A Linux triple cx has toolchains for, without compilers of the user's own.
    std::optional<compilers::ManagedTarget> cross;
    std::optional<std::string> mingw; // or a MinGW-w64 triple: CMake's name of its processor
    if (triple) {
        const auto in_manifest = root.platforms.find(*triple);
        const auto in_config = config.platforms.find(*triple);
        cross = compilers::managed_target(*triple);
        mingw = compilers::mingw_processor(*triple);
        if (in_manifest == root.platforms.end() && in_config == config.platforms.end() && !cross && !mingw) {
            std::string known;
            for (const auto& [t, _] : root.platforms) {
                known += (known.empty() ? "" : ", ") + t;
            }
            for (const auto& [t, _] : config.platforms) {
                known += (known.empty() ? "" : ", ") + t;
            }
            return fail("unknown target `{0}`: add a `[target.{0}]` section with `cmake-toolchain-file` to cx.toml "
                        "or `.cx/config.toml`{1}",
                        *triple, known.empty() ? std::string{} : std::format(" (known targets: {})", known));
        }
        PlatformSpec merged = in_manifest != root.platforms.end() ? in_manifest->second : PlatformSpec{};
        if (in_config != config.platforms.end()) {
            const auto& c = in_config->second;
            merged.toolchain_file = c.toolchain_file ? c.toolchain_file : merged.toolchain_file;
            merged.sysroot = c.sysroot ? c.sysroot : merged.sysroot;
            merged.runner = c.runner ? c.runner : merged.runner;
            merged.cc = c.cc ? c.cc : merged.cc;
            merged.cxx = c.cxx ? c.cxx : merged.cxx;
            merged.cmake_defines = c.cmake_defines ? c.cmake_defines : merged.cmake_defines;
            merged.static_link = c.static_link ? c.static_link : merged.static_link;
        }
        if (merged.cc || merged.cxx || merged.toolchain_file) {
            cross.reset(); // the section's own compilers
            mingw.reset();
        }
        // musl programs are linked statically unless the target says otherwise; so are MinGW-w64's,
        // which would need libstdc++'s, libgcc's and winpthreads' DLLs next to them.
        out.static_link = merged.static_link.value_or(mingw || cfg::from_triple(*triple).env == "musl");
        out.triple = triple;
        out.toolchain_file = merged.toolchain_file;
        out.sysroot = merged.sysroot;
        out.runner = merged.runner.value_or(std::vector<std::string>{});
        out.cmake_defines = merged.cmake_defines.value_or(std::map<std::string, std::string>{});
        if (merged.cc) {
            cc = merged.cc;
            cc_key = std::format("target.{}.cc", *triple);
        }
        if (merged.cxx) {
            cxx = merged.cxx;
            cxx_key = std::format("target.{}.cxx", *triple);
        }
        if (out.toolchain_file && !fs::exists(*out.toolchain_file)) {
            return fail("`target.{}.cmake-toolchain-file` doesn't exist: `{}`", *triple, out.toolchain_file->string());
        }
    }
    // CMake would read this variable itself, but the Ninja backend has to know that there is a file whose
    // flags it must ask CMake for; otherwise only the dependencies CMake builds would get them.
    if (const char* env = std::getenv("CMAKE_TOOLCHAIN_FILE"); env != nullptr && *env != '\0') {
        std::error_code ec;
        const std::filesystem::path given{env};
        const auto file = std::filesystem::absolute(given, ec);
        const bool found = !ec && fs::exists(file);
        if (!out.toolchain_file) {
            if (!found) {
                return fail("`CMAKE_TOOLCHAIN_FILE` names a file that doesn't exist: `{}`", given.string());
            }
            out.toolchain_file = file;
        }
        // CMake 4.5 reads the variable again in the projects of its compiler checks, which are in other directories.
        if (found && given.is_relative()) {
            if (auto set = process::set_environment("CMAKE_TOOLCHAIN_FILE", file.generic_string()); !set) {
                return forward_error(set);
            }
        }
    }
    // CC and CXX in the environment win. They are passed explicitly too, because CMake
    // ignores them once a build directory has a compiler.
    if (const char* env = std::getenv("CC"); env != nullptr && *env != '\0') {
        cc = env;
        cc_key = "CC";
    }
    if (const char* env = std::getenv("CXX"); env != nullptr && *env != '\0') {
        cxx = env;
        cxx_key = "CXX";
    }
    std::optional<compilers::Spec> spec;
    if (compiler) {
        auto parsed = compilers::parse_spec(*compiler);
        if (!parsed) {
            return forward_error(parsed);
        }
        spec = std::move(*parsed);
    }
    // MSVC's environment, before anything is looked up in PATH. Only the compilers that name MSVC
    // need it to exist; the default ("system") goes on with whatever else is in PATH.
    if (!triple && !(cc && cxx && !msvc::needs_environment(*cc) && !msvc::needs_environment(*cxx))) {
        const bool required = spec && (spec->family == compilers::Family::Msvc || spec->clang_cl) && !(cc && cxx);
        if (auto loaded = msvc::load(required ? spec->text() : "system"); !loaded && required) {
            return std::unexpected(Error{std::format("{} ({})", loaded.error().message(), compiler_origin)});
        }
    }
    if (cc) {
        auto found = find_compiler(*cc, cc_key);
        if (!found) {
            return forward_error(found);
        }
        out.cc = std::move(*found);
        out.cc_key = cc_key;
    }
    if (cxx) {
        auto found = find_compiler(*cxx, cxx_key);
        if (!found) {
            return forward_error(found);
        }
        out.cxx = std::move(*found);
        out.cxx_key = cxx_key;
    }
    if (spec) {
        out.compiler = *spec;
        out.compiler_origin = compiler_origin;
    }
    // A compiler both CC and CXX (or `cc` and `cxx`) override is never needed.
    if (out.cc && out.cxx) {
        return out;
    }
    if (mingw) {
        return use_mingw(out, *triple, *mingw);
    }
    if (cross) {
        return use_managed_cross(out, *cross, fetch, compiler_origin);
    }
    if (out.compiler.family == compilers::Family::Msvc || out.compiler.clang_cl) {
        // Checked again: load() has nothing to do in a Developer Prompt, or for a `--target`.
        if (!process::find_program("cl")) {
            if (auto vs = compilers::find_visual_studio(out.compiler.text()); !vs) {
                return std::unexpected(Error{std::format("{} ({})", vs.error().message(), compiler_origin)});
            }
        }
    }
    if (out.compiler.managed()) {
        auto release = compilers::resolve(out.compiler, fetch, compiler_origin);
        if (!release) {
            return forward_error(release);
        }
        if (*release) {
            if (!out.cc) {
                out.cc = out.compiler.clang_cl ? compilers::program(**release, "clang-cl")
                                               : compilers::c_compiler(**release);
                out.cc_key = "toolchain.compiler";
            }
            if (!out.cxx) {
                out.cxx = out.compiler.clang_cl ? compilers::program(**release, "clang-cl")
                                                : compilers::cxx_compiler(**release);
                out.cxx_key = "toolchain.compiler";
            }
            out.managed = std::move(*release);
        }
    }
    return out;
}

} // namespace cx
