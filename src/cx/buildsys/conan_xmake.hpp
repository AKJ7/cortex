/**
 * @file conan_xmake.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Dependencies from Conan and xmake (roadmap 70): the generated conanfile.txt, the Conan
 *        settings cx derives, `xrepo` command lines, imported targets from `xrepo fetch`, and
 *        the lockfiles `cx-conan.lock` and `cx-xmake.lock`.
 *
 * Both back ends run in `foreign::prepare`, before CMake configures, like vcpkg's. Conan installs
 * every `conan` dependency from one conanfile.txt in `target/conan/<profile>/` with `CMakeDeps`
 * (never `CMakeToolchain`, which would fight `[toolchain]`), and the generated CMake finds them
 * with find_package() under `CX_CONAN_PREFIX`. xrepo installs each `xmake` dependency; since it
 * writes no CMake package files, cx turns `xrepo fetch --json` into `IMPORTED INTERFACE` targets
 * in `target/xmake/<profile>/cx-xrepo.cmake` (`CX_XREPO_CMAKE`). A stamp per back end covers the
 * tool, the settings, what is installed and the lockfile, so a warm build runs neither tool.
 * Neither enters the solver or cx.lock.
 */
#pragma once

#include "cx/project/cfg.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx {
struct Resolution;
struct ResolvedPackage;
struct Manifest;
struct Toolchain;
} // namespace cx

namespace cx::conan_xmake {

/** @brief What both back ends need to know about the build. */
struct Context {
    /** `target/` of the root. */
    std::filesystem::path target_dir;
    /** The root's directory, where `cx-conan.lock` and `cx-xmake.lock` live. */
    std::filesystem::path root_dir;
    /** The profile's name, for the install directories. */
    std::string profile = "debug";
    /** CMake's build type: Conan's `build_type`, xrepo's mode. */
    std::string build_type = "Debug";
    /** `--locked`: fail instead of changing a lockfile. */
    bool locked = false;
};

/** @brief Conan's settings for the root: `os`, `arch`, `build_type`, the standard, and a managed compiler. */
using Settings = std::vector<std::pair<std::string, std::string>>;

/**
 * @brief The Conan settings cx knows: `os`/`arch` from the platform, `build_type` from the profile,
 *        `compiler.cppstd` (or `compiler.cstd`) from `package.standard`, and `compiler`/
 *        `compiler.version` for a managed compiler. The rest comes from the detected profile.
 *
 * @param platform The platform built for
 * @param root The root manifest (language and standard)
 * @param managed_clang The managed Clang's version, if the toolchain is one
 * @param build_type CMake's build type
 * @return The settings, in a fixed order
 */
Settings conan_settings(const cfg::Platform& platform, const Manifest& root,
                        const std::optional<std::string>& managed_clang, std::string_view build_type);

/**
 * @brief One `[options]` line: `KEY=VALUE` becomes `<name>/<all>:KEY=VALUE` (`/` then `*`); one with a `:` is kept.
 *
 * @param reference_name The package's Conan name
 * @param option The option as written
 * @return The line
 */
std::string conan_option(std::string_view reference_name, std::string_view option);

/**
 * @brief The conanfile.txt that installs the resolution's Conan packages, or nullopt when there are none.
 *
 * Requirements are sorted; every package is static (`*:shared=False`, dependencies are
 * always static), then each package's `options` and the options its features set.
 *
 * @param resolution The resolved graph
 * @return The file's text
 */
std::optional<std::string> conanfile(const Resolution& resolution);

/** @brief An xrepo target: `-p`, `-a` and `-m`. */
struct XrepoTarget {
    std::string plat;
    std::string arch;
    std::string mode;
};

/**
 * @brief xrepo's platform, architecture and mode for a cx platform and build type.
 *
 * @param platform The platform built for
 * @param build_type CMake's build type (`Debug` is xrepo's debug mode, anything else release)
 * @return The target, or nullopt for a platform xmake has no name for
 */
std::optional<XrepoTarget> xrepo_target(const cfg::Platform& platform, std::string_view build_type);

/**
 * @brief The arguments of `xrepo install` or `xrepo fetch` for one package (after the subcommand).
 *
 * @param target The platform, architecture and mode
 * @param configs The package's options, as `KEY=VALUE`
 * @param managed_clang Whether the toolchain is a managed Clang (`--toolchain=clang`)
 * @param spec The package spec, its version pinned or not
 * @return The arguments
 */
std::vector<std::string> xrepo_arguments(const XrepoTarget& target, const std::vector<std::string>& configs,
                                         bool managed_clang, const std::string& spec);

/** @brief What `xrepo fetch --json` reports for a package and its dependencies, merged. */
struct Fetched {
    std::string version;
    std::vector<std::string> include_dirs;
    std::vector<std::string> link_dirs;
    std::vector<std::string> links;
    std::vector<std::string> defines;
};

/**
 * @brief Reads `xrepo fetch --json` output: an array of packages (the first one is the package asked for).
 *
 * @param json The output
 * @return The merged lists, or an error when it isn't such an array
 */
Result<Fetched> parse_fetch(std::string_view json);

/**
 * @brief The CMake that defines `<name>::<name>` as an `IMPORTED INTERFACE` target from a fetch.
 *
 * @param name The dependency name
 * @param fetched What xrepo reported
 * @return The CMake text
 */
std::string imported_target(const std::string& name, const Fetched& fetched);

/** @brief One entry of `cx-xmake.lock`: the version xrepo resolved for a spec and its configs. */
struct XmakePin {
    std::string name;
    std::string spec;
    std::string version;
    std::vector<std::string> configs;

    bool operator==(const XmakePin&) const = default;
};

/**
 * @brief Reads `cx-xmake.lock`.
 *
 * @param text The file's text
 * @return The pins, or an error for a malformed file
 */
Result<std::vector<XmakePin>> parse_xmake_lock(std::string_view text);

/**
 * @brief Writes `cx-xmake.lock`, sorted by name.
 *
 * @param pins The pins
 * @return The file's text
 */
std::string write_xmake_lock(std::vector<XmakePin> pins);

/**
 * @brief Installs the resolution's Conan packages unless the stamp says they are, and returns the `-D` arguments.
 *
 * @param resolution The resolved graph
 * @param toolchain The toolchain (platform, compilers, managed Clang)
 * @param context The build
 * @return `-DCX_CONAN_PREFIX=...`, none without Conan packages, or an error when Conan fails or cx is offline
 */
Result<std::vector<std::string>> prepare_conan(const Resolution& resolution, const Toolchain& toolchain,
                                               const Context& context);

/**
 * @brief Installs the resolution's xmake packages unless the stamp says they are, and returns the `-D` arguments.
 *
 * @param resolution The resolved graph
 * @param toolchain The toolchain (platform, managed Clang)
 * @param context The build
 * @return `-DCX_XREPO_CMAKE=...`, none without xmake packages, or an error when xrepo fails or cx is offline
 */
Result<std::vector<std::string>> prepare_xmake(const Resolution& resolution, const Toolchain& toolchain,
                                               const Context& context);

/** @brief The tool that installed a package. */
enum class Tool { Conan, Xmake };

/** @brief A package a Conan or xmake install brings into the build, its dependencies' included. */
struct Installed {
    Tool tool = Tool::Conan;
    /** The tool's name for it (`zlib`). */
    std::string name;
    std::string version;

    bool operator==(const Installed&) const = default;
};

/**
 * @brief The packages `cx-conan.lock` lists as `requires`: everything Conan links, transitive ones included.
 *
 * `build_requires` are left out: tools Conan runs, never linked.
 *
 * @param json The lockfile's text
 * @return The packages, or an error when it isn't a Conan 2 lockfile
 */
Result<std::vector<Installed>> conan_lock_packages(std::string_view json);

/**
 * @brief Libraries that come into the build twice: from a Conan or xmake install and from another source.
 *
 * Names are compared without case and with `-` as `_`, against each package's cx name and its name
 * where it comes from (the Conan reference's, the xrepo spec's, the vcpkg port's, the system
 * package's). Packages from the same tool are one install, so they never clash.
 *
 * @param resolution The resolved graph
 * @param installed What Conan and xrepo install
 * @return One warning per clash, saying how to keep one copy; sorted
 */
std::vector<std::string> overlaps(const Resolution& resolution, const std::vector<Installed>& installed);

/**
 * @brief Warns about the libraries `overlaps()` finds, from `cx-conan.lock` and `cx-xmake.lock`.
 *
 * Call it after both installs. A lockfile cx can't read only skips its part: the check never fails a build.
 *
 * @param resolution The resolved graph
 * @param context The build
 */
void warn_overlaps(const Resolution& resolution, const Context& context);

/**
 * @brief Forgets pinned Conan and xmake versions for `cx update`: all of them, or the named packages'.
 *
 * @param root_dir The root's directory
 * @param resolution The resolved graph (for the Conan names of `names`)
 * @param names The packages `cx update` names; empty: all
 * @return Nothing, or an error when a lockfile can't be changed
 */
Result<void> forget_pins(const std::filesystem::path& root_dir, const Resolution& resolution,
                         const std::vector<std::string>& names);

} // namespace cx::conan_xmake
