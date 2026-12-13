/**
 * @file foreign.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Dependencies with other build systems: detection, vcpkg ports and the tools they need (roadmap 43).
 */
#include "cx/buildsys/foreign.hpp"

#include "cx/buildsys/conan_xmake.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/json.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <print>

namespace cx::foreign {

namespace {

using std::filesystem::path;

bool has_configure(const path& dir) {
    return fs::exists(dir / "configure") || fs::exists(dir / "configure.ac") || fs::exists(dir / "configure.in");
}

bool has_sconstruct(const path& dir) {
    return fs::exists(dir / "SConstruct") || fs::exists(dir / "Sconstruct") || fs::exists(dir / "sconstruct");
}

std::string cmake_list(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : ";") + item;
    }
    return out;
}

std::optional<std::string> env(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return std::string{value};
}

/// Runs vcpkg install for `manifest` unless the same install is done already, and
/// returns the installed prefix (`<install root>/<triplet>`).
Result<path> install_ports(const std::string& manifest, const std::string& triplet, const path& target_dir) {
    const auto manifest_dir = target_dir / "cx" / "vcpkg" / triplet;
    const auto install_root = target_dir / "vcpkg" / triplet;
    const auto prefix = install_root / triplet;
    const auto stamp_path = install_root / "cx-vcpkg.stamp";
    return provision::require(provision::Tool::Vcpkg).and_then([&](const provision::Located& vcpkg) -> Result<path> {
        // The stamp records what was installed: a build with the same ports never runs
        // vcpkg again, so it makes no requests.
        const std::string stamp = std::format("{}\n{}\n{}", vcpkg.program.string(), triplet, manifest);
        if (fs::exists(stamp_path) && fs::exists(prefix)) {
            if (auto previous = fs::read_file(stamp_path); previous && *previous == stamp) {
                return prefix;
            }
        }
        if (http::offline()) {
            return fail("the vcpkg dependencies need to be installed (`vcpkg install`), but cx is offline; build "
                        "once without `--offline`");
        }
        std::vector<std::string> argv{vcpkg.program.string(),
                                      "install",
                                      "--triplet=" + triplet,
                                      "--x-manifest-root=" + manifest_dir.string(),
                                      "--x-install-root=" + install_root.string()};
        term::status("Installing", "vcpkg ports for {} (`{}`)", triplet, install_root.string());
        return fs::write_if_changed(manifest_dir / "vcpkg.json", manifest)
            .and_then([&](bool) { return fs::create_directories(install_root); })
            .and_then([&]() -> Result<void> {
                if (term::verbose()) {
                    return process::run_checked(argv, {.stdout_to_stderr = true})
                        .transform([](const process::Output&) {});
                }
                return process::run(argv, {.capture_stdout = true})
                    .and_then([&](const process::Output& out) -> Result<void> {
                        if (!out.ok()) {
                            std::print(stderr, "{}", out.stdout_text);
                            return fail("`vcpkg install` failed (exit code {}); its output is above", out.exit_code);
                        }
                        return {};
                    });
            })
            .and_then([&] { return fs::write_file(stamp_path, stamp); })
            .transform([&] { return prefix; });
    });
}

} // namespace

Result<BuildSystem> detect(const path& dir, BuildSystem declared, std::string_view name) {
    const bool cmake = fs::exists(dir / "CMakeLists.txt");
    switch (declared) {
    case BuildSystem::Auto:
        if (cmake) {
            return BuildSystem::CMake;
        }
        if (has_configure(dir)) {
            return BuildSystem::Configure;
        }
        if (has_sconstruct(dir)) {
            return BuildSystem::SCons;
        }
        return fail("dependency `{}` at `{}` has no cx.toml, CMakeLists.txt, configure script or SConstruct, so cx "
                    "doesn't know how to build it",
                    name, dir.string());
    case BuildSystem::CMake:
        if (!cmake) {
            return fail("dependency `{}` sets `build-system = \"cmake\"`, but `{}` has no CMakeLists.txt", name,
                        dir.string());
        }
        return declared;
    case BuildSystem::Configure:
        if (!has_configure(dir)) {
            return fail("dependency `{}` sets `build-system = \"configure\"`, but `{}` has neither a configure script "
                        "nor a configure.ac",
                        name, dir.string());
        }
        return declared;
    case BuildSystem::SCons:
        if (!has_sconstruct(dir)) {
            return fail("dependency `{}` sets `build-system = \"scons\"`, but `{}` has no SConstruct", name,
                        dir.string());
        }
        return declared;
    }
    return declared;
}

ResolvedPackage::Kind package_kind(BuildSystem build_system) {
    switch (build_system) {
    case BuildSystem::Configure: return ResolvedPackage::Kind::Configure;
    case BuildSystem::SCons: return ResolvedPackage::Kind::SCons;
    case BuildSystem::Auto:
    case BuildSystem::CMake: return ResolvedPackage::Kind::CMake;
    }
    return ResolvedPackage::Kind::CMake;
}

std::optional<std::string> vcpkg_triplet(const cfg::Platform& platform) {
    std::string arch;
    if (platform.arch == "x86_64") {
        arch = "x64";
    } else if (platform.arch == "aarch64") {
        arch = "arm64";
    } else if (platform.arch == "x86" || platform.arch == "arm" || platform.arch == "riscv64") {
        arch = platform.arch;
    } else if (platform.arch == "wasm32" && platform.os == "emscripten") {
        return "wasm32-emscripten"; // roadmap 56's preset
    } else {
        return std::nullopt;
    }
    if (platform.os == "windows") {
        // Static libraries with the DLL runtime (CMake's default /MD): executables run
        // without copying vcpkg's DLLs next to them.
        return arch + (platform.env == "gnu" ? "-mingw-static" : "-windows-static-md");
    }
    if (platform.os == "macos") {
        return arch + "-osx";
    }
    for (std::string_view os : {"linux", "android", "freebsd", "ios"}) {
        if (platform.os == os) {
            return arch + "-" + std::string{os};
        }
    }
    return std::nullopt;
}

std::optional<std::string> vcpkg_manifest(const Resolution& resolution) {
    std::vector<const ResolvedPackage*> ports;
    for (const auto& pkg : resolution.packages) {
        if (pkg.kind == ResolvedPackage::Kind::Vcpkg) {
            ports.push_back(&pkg);
        }
    }
    if (ports.empty()) {
        return std::nullopt;
    }
    std::ranges::sort(ports, {}, [](const ResolvedPackage* p) { return p->declaration.vcpkg.port; });
    json::Array dependencies;
    for (const auto* pkg : ports) {
        const auto& dep = pkg->declaration;
        if (dep.features.empty() && dep.default_features) {
            dependencies.emplace_back(dep.vcpkg.port);
            continue;
        }
        json::Value entry = json::Object{};
        entry.set("name", dep.vcpkg.port);
        if (!dep.default_features) {
            entry.set("default-features", false);
        }
        if (!dep.features.empty()) {
            auto features = dep.features;
            std::ranges::sort(features);
            entry.set("features", json::strings(features));
        }
        dependencies.push_back(std::move(entry));
    }
    json::Value manifest = json::Object{};
    manifest.set("dependencies", std::move(dependencies));
    return manifest.dump() + "\n";
}

std::vector<std::string> libraries(const ResolvedPackage& pkg) {
    if (!pkg.declaration.libs.empty()) {
        return pkg.declaration.libs;
    }
    std::string_view name = pkg.name;
    if (name.starts_with("lib") && name.size() > 3) {
        name.remove_prefix(3);
    }
    return {std::string{name}};
}

std::vector<std::string> include_dirs(const ResolvedPackage& pkg) {
    if (!pkg.declaration.include_dirs.empty()) {
        return pkg.declaration.include_dirs;
    }
    if (pkg.kind == ResolvedPackage::Kind::SCons && !fs::is_directory(pkg.source_dir / "include")) {
        return {"."};
    }
    return {"include"};
}

bool needs_autoreconf(const ResolvedPackage& pkg) {
    return pkg.kind == ResolvedPackage::Kind::Configure && !fs::exists(pkg.source_dir / "configure") &&
           has_configure(pkg.source_dir);
}

Result<std::vector<std::string>> prepare(const Resolution& resolution, const Toolchain& toolchain,
                                         const path& target_dir, bool host_build, std::string_view profile,
                                         std::string_view build_type, bool locked) {
    std::vector<std::string> args;
    // Roadmap 70: Conan and xmake packages, each with its own stamp.
    const conan_xmake::Context context{.target_dir = target_dir,
                                       .root_dir = resolution.root.root,
                                       .profile = std::string{host_build ? "host-" : ""} + std::string{profile},
                                       .build_type = std::string{build_type},
                                       .locked = locked};
    auto conan = conan_xmake::prepare_conan(resolution, toolchain, context);
    if (!conan) {
        return forward_error(conan);
    }
    args.insert(args.end(), conan->begin(), conan->end());
    auto xmake = conan_xmake::prepare_xmake(resolution, toolchain, context);
    if (!xmake) {
        return forward_error(xmake);
    }
    args.insert(args.end(), xmake->begin(), xmake->end());
    // The host build of build-dependencies installs the same packages: warn once.
    if (!host_build) {
        conan_xmake::warn_overlaps(resolution, context);
    }
    bool configure = false;
    bool autoreconf = false;
    bool scons = false;
    for (const auto& pkg : resolution.packages) {
        configure = configure || pkg.kind == ResolvedPackage::Kind::Configure;
        autoreconf = autoreconf || needs_autoreconf(pkg);
        scons = scons || pkg.kind == ResolvedPackage::Kind::SCons;
    }
    if (configure) {
        auto make = provision::require(provision::Tool::Make);
        if (!make) {
            return forward_error(make);
        }
        args.push_back("-DCX_TOOL_MAKE=" + make->program.generic_string());
    }
    if (autoreconf) {
        auto tool = provision::require(provision::Tool::Autoreconf);
        if (!tool) {
            return forward_error(tool);
        }
        args.push_back("-DCX_TOOL_AUTORECONF=" + tool->program.generic_string());
    }
    if (scons) {
        auto command = provision::scons_command();
        if (!command) {
            return forward_error(command);
        }
        args.push_back("-DCX_TOOL_SCONS=" + cmake_list(*command));
    }
    // Roadmap 46: pkg-config modules are found by CMake's FindPkgConfig with the program cx chose.
    if (std::ranges::any_of(resolution.packages, [](const ResolvedPackage& pkg) {
            return pkg.kind == ResolvedPackage::Kind::System && pkg.declaration.system.pkg_config;
        })) {
        auto tool = provision::require(provision::Tool::PkgConfig);
        if (!tool) {
            return forward_error(tool);
        }
        args.push_back("-DPKG_CONFIG_EXECUTABLE=" + tool->program.generic_string());
    }
    if ((configure || scons) && toolchain.triple) {
        args.push_back("-DCX_TARGET_TRIPLE=" + *toolchain.triple);
    }
    const auto manifest = vcpkg_manifest(resolution);
    if (!manifest) {
        return args;
    }
    auto triplet = env(host_build ? "VCPKG_DEFAULT_HOST_TRIPLET" : "VCPKG_DEFAULT_TRIPLET");
    if (!triplet) {
        const auto platform = toolchain.triple && !host_build ? cfg::from_triple(*toolchain.triple) : cfg::host();
        triplet = vcpkg_triplet(platform);
        if (!triplet) {
            return fail("cx doesn't know the vcpkg triplet for `{}`; set `{}` to one (see `vcpkg help triplet`)",
                        toolchain.triple.value_or("this platform"),
                        host_build ? "VCPKG_DEFAULT_HOST_TRIPLET" : "VCPKG_DEFAULT_TRIPLET");
        }
    }
    return install_ports(*manifest, *triplet, target_dir).transform([&](const path& prefix) {
        args.push_back("-DCX_VCPKG_PREFIX=" + prefix.generic_string());
        return std::move(args);
    });
}

} // namespace cx::foreign
