#pragma once

// Dependencies built or installed by other tools (roadmap 43): vcpkg ports, projects
// with a `configure` script, and SCons projects.
//
// - vcpkg ports are installed before CMake configures, by `vcpkg install` in manifest
//   mode with a vcpkg.json cx writes (target/cx/vcpkg/<triplet>/), into
//   target/vcpkg/<triplet>/. The generated CMake finds them with find_package(), with
//   that prefix first in CMAKE_PREFIX_PATH.
// - configure and SCons projects are ExternalProjects of the generated CMake: built at
//   build time from a copy of their sources, with the compilers CMake found, and wrapped
//   in an INTERFACE target `<name>::<name>` that links their static libraries.
//
// The tools come from provision (make, autoreconf, Python and SCons, vcpkg) and are
// passed to CMake as cache variables, so the generated CMakeLists.txt doesn't depend
// on where they are.

#include "cx/buildsys/toolchain.hpp"
#include "cx/project/cfg.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cx::foreign {

/// How a source directory without a cx.toml is built: the declared `build-system`, or
/// with `Auto` the first of CMakeLists.txt, configure (or configure.ac), SConstruct.
/// Fails when the directory has none of them, or not the declared one.
Result<BuildSystem> detect(const std::filesystem::path& dir, BuildSystem declared, std::string_view name);

/// The package kind for a build system (`Auto` is never passed: detect() decides it).
ResolvedPackage::Kind package_kind(BuildSystem build_system);

/// The vcpkg triplet for a platform: "x64-linux", "arm64-osx", "x64-windows-static-md",
/// "x64-mingw-static", ... nullopt when cx doesn't know one (set VCPKG_DEFAULT_TRIPLET).
std::optional<std::string> vcpkg_triplet(const cfg::Platform& platform);

/// The vcpkg.json that installs the resolution's vcpkg packages (sorted by port), or
/// nullopt when there are none.
std::optional<std::string> vcpkg_manifest(const Resolution& resolution);

/// The libraries of a configure or SCons package, as `[<dir>/]<name>` (`libs`, else the
/// package name without a `lib` prefix).
std::vector<std::string> libraries(const ResolvedPackage& pkg);

/// The include directories of a configure package (relative to its install prefix) or
/// SCons package (relative to its source tree).
std::vector<std::string> include_dirs(const ResolvedPackage& pkg);

/// Whether a configure package needs `autoreconf` first: it has configure.ac but no configure.
bool needs_autoreconf(const ResolvedPackage& pkg);

/// Gets what the resolution's foreign packages need before CMake configures: installs
/// vcpkg ports (only when the set of ports or the triplet changed), finds make, autoreconf
/// and SCons. Returns the `-D` arguments for the configure step, none when there are no
/// such packages. `host_build`: for the host tree of a cross build (roadmap 25), whose
/// vcpkg triplet is VCPKG_DEFAULT_HOST_TRIPLET's.
///
/// Roadmap 70: also installs Conan and xmake packages, for `profile` (the install
/// directories) and `build_type` (Conan's build_type, xrepo's mode); `locked` fails instead
/// of changing `cx-conan.lock` or `cx-xmake.lock`.
Result<std::vector<std::string>> prepare(const Resolution& resolution, const Toolchain& toolchain,
                                         const std::filesystem::path& target_dir, bool host_build = false,
                                         std::string_view profile = "debug", std::string_view build_type = "Debug",
                                         bool locked = false);

} // namespace cx::foreign
