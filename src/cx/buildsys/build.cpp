/**
 * @file build.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Configuring and building the generated CMake project, and the build's output files.
 */
#include "cx/buildsys/build.hpp"

#include "cx/buildsys/artifact_store.hpp"

#include "cx/buildsys/build_output.hpp"
#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/compile_commands.hpp"
#include "cx/buildsys/foreign.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/cli/messages.hpp"
#include "cx/config/config.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <ranges>
#include <thread>

namespace cx {

namespace {

using std::filesystem::path;

/// Finds CMake in PATH, or downloads the pinned release (see provision.hpp).
Result<void> require_cmake() {
    return provision::require(provision::Tool::CMake).transform([](const provision::Located &) {});
}

/// The CMake that require_cmake() found (provision looks it up once per run).
std::string cmake_program() {
    auto cmake = provision::require(provision::Tool::CMake);
    return cmake ? cmake->program.string() : std::string{"cmake"};
}

/// CMake 4.4 replaced `--no-warn-unused-cli` (deprecated since, with a warning on every
/// configure) by `-Wno-unused-cli`, which older versions don't understand.
std::string no_unused_cli_flag() {
    auto cmake = provision::require(provision::Tool::CMake);
    const bool new_spelling = cmake && !cmake->version.empty() && provision::at_least(cmake->version, "4.4");
    return new_spelling ? "-Wno-unused-cli" : "--no-warn-unused-cli";
}

Result<void> check_buildable(const Manifest &manifest) {
    return scan_layout(manifest).and_then([&](const PackageLayout &layout) -> Result<void> {
        if (!layout.has_library() && layout.of(Target::Kind::Bin).empty()) {
            return fail("nothing to build: add `src/main.{}` for a binary or `include/` and `src/` for a library",
                        manifest.language == Language::C ? "c" : "cpp");
        }
        return {};
    });
}

/// Runs a command, hiding its stdout unless verbose; replays it if the command fails.
Result<void> run_quietly(const std::vector<std::string> &argv, std::string_view what) {
    if (term::verbose()) {
        return process::run_checked(argv, {.stdout_to_stderr = true}).transform([](const process::Output &) {});
    }
    return process::run(argv, {.capture_stdout = true}).and_then([&](const process::Output &out) -> Result<void> {
        if (!out.ok()) {
            std::print(stderr, "{}", out.stdout_text);
            return fail("{} failed (exit code {})", what, out.exit_code);
        }
        return {};
    });
}

/// Configures when there is no cache yet or the configure arguments changed.
/// (CMake itself re-configures when the generated CMakeLists.txt changes.)
/// The compiler launcher from `build.compiler-cache`: with "auto", sccache or ccache
/// when one is installed. Empty for none.
Result<std::string> compiler_launcher() {
    const auto setting = config::current().compiler_cache();
    if (setting == "none") {
        return std::string{};
    }
    if (setting == "auto") {
        for (const auto *tool : {"sccache", "ccache"}) {
            if (auto found = process::find_program(tool)) {
                return found->generic_string();
            }
        }
        return std::string{};
    }
    if (auto found = process::find_program(setting)) {
        return found->generic_string();
    }
    return fail("`build.compiler-cache` is `{}`, which was not found in PATH; install it, or set "
                "`build.compiler-cache = \"auto\"` (or \"none\")",
                setting);
}

std::string cmake_list(const std::vector<std::string> &items) {
    std::string out;
    for (const auto &item : items) {
        out += (out.empty() ? "" : ";") + item;
    }
    return out;
}

Result<void> configure(const path &source_dir, const path &build_dir, const path &output_dir, const Profile &profile,
                       const Toolchain &toolchain, const std::string &install_lib,
                       const std::vector<std::string> &extra_args = {}) {
    std::vector<std::string> args{
        // Its path is part of the stamp: switching to another CMake configures again.
        cmake_program(),
        // Not every generated project uses every variable below (a header-only package has no targets).
        no_unused_cli_flag(),
        "-S",
        source_dir.string(),
        "-B",
        build_dir.string(),
        std::format("-DCMAKE_BUILD_TYPE={}", profile.cmake_build_type()),
        std::format("-DCX_OUTPUT_DIR={}", output_dir.generic_string()),
        // The profile, applied by the generated CMakeLists.txt (see cmake_gen.cpp).
        std::format("-DCX_PROFILE={}", profile.name),
        std::format("-DCX_OPT_LEVEL={}", profile.overrides_opt_level() ? profile.opt_level : ""),
        std::format("-DCX_DEBUG_INFO={}", profile.overrides_debug() ? (profile.debug ? "ON" : "OFF") : ""),
        std::format("-DCX_LTO={}", profile.lto ? "ON" : "OFF"),
        std::format("-DCX_SANITIZE={}", cmake_list(profile.sanitizers)),
        std::format("-DCX_COVERAGE={}", profile.coverage ? (profile.coverage_all ? "ALL" : "ROOT") : "OFF"),
        std::format("-DCX_FUZZ={}", profile.fuzz ? "ON" : "OFF"),
        std::format("-DCX_UNITY={}", profile.unity ? "ON" : "OFF"),
        std::format("-DCX_UNITY_BATCH_SIZE={}",
                    profile.unity_batch_size > 0 ? std::to_string(profile.unity_batch_size) : ""),
        std::format("-DCX_PROFILE_DEFINES={}", cmake_list(profile.defines)),
        std::format("-DCX_PROFILE_FLAGS={}", cmake_list(profile.flags)),
        std::format("-DCX_PROFILE_LINK_FLAGS={}", cmake_list(profile.link_flags)),
        // Build output goes to our stderr. Ninja pipes compiler output, so compilers
        // never see a terminal; tell them explicitly whether to color diagnostics.
        std::format("-DCMAKE_COLOR_DIAGNOSTICS={}", term::colors_enabled(term::Stream::Err) ? "ON" : "OFF"),
        std::format("-DCMAKE_COLOR_MAKEFILE={}", term::colors_enabled(term::Stream::Err) ? "ON" : "OFF"),
    };
    const auto toolchain_args = toolchain.cmake_args();
    args.insert(args.end(), toolchain_args.begin(), toolchain_args.end());
    auto launcher = compiler_launcher();
    if (!launcher) {
        return forward_error(launcher);
    }
    // The artifact cache directory; empty turns it off (see cmake_gen.cpp).
    auto cache = fs::cache_dir();
    args.push_back("-DCX_ARTIFACT_CACHE=" +
                   (config::current().artifact_cache() && cache ? (*cache / "artifacts").generic_string() : ""));
    args.push_back("-DCX_INSTALL_LIB=" + install_lib);
    // CMake's experimental `import std` gate is a UUID that changes with every CMake
    // release, so cx only passes one on (it must be set before project()).
    if (const char *gate = std::getenv("CX_CMAKE_IMPORT_STD_GATE"); gate != nullptr && *gate != '\0') {
        args.push_back(std::format("-DCMAKE_EXPERIMENTAL_CXX_IMPORT_STD={}", gate));
    }
    args.push_back("-DCMAKE_C_COMPILER_LAUNCHER=" + *launcher);
    args.push_back("-DCMAKE_CXX_COMPILER_LAUNCHER=" + *launcher);
    args.insert(args.end(), extra_args.begin(), extra_args.end());
    // The generator is fixed at first configure, so it is not part of the stamp.
    std::string stamp;
    for (const auto &arg : args) {
        stamp += arg + '\n';
    }
    const auto stamp_path = build_dir / "cx-configure.stamp";
    const auto previous = fs::exists(stamp_path) ? fs::read_file(stamp_path) : Result<std::string>{""};
    // A different compiler or toolchain file needs a fresh cache. CMake would delete
    // it on its own, but then forget every other -D argument; start over instead. So
    // does another vcpkg prefix (triplet): find_package() results are cached.
    const auto toolchain_lines = [](std::string_view text) {
        std::string out;
        for (auto part : text | std::views::split('\n')) {
            std::string_view line{part.begin(), part.end()};
            for (std::string_view key :
                 {"-DCMAKE_C_COMPILER=", "-DCMAKE_CXX_COMPILER=", "-DCMAKE_TOOLCHAIN_FILE=", "-DCMAKE_SYSROOT=",
                  "-DCX_VCPKG_PREFIX="}) {
                if (line.starts_with(key)) {
                    out += std::string{line} + '\n';
                }
            }
        }
        return out;
    };
    if (previous && !previous->empty() && toolchain_lines(*previous) != toolchain_lines(stamp)) {
        (void)fs::remove_file(build_dir / "CMakeCache.txt");
        (void)fs::remove_all(build_dir / "CMakeFiles");
    }
    const bool fresh = !fs::exists(build_dir / "CMakeCache.txt");
    // `compiler = "msvc"` outside a developer prompt (no `cl` in PATH): Ninja would not
    // find MSVC, but CMake's default generator, Visual Studio's, does.
    const bool visual_studio = toolchain.compiler.family == compilers::Family::Msvc && !toolchain.cc &&
                               !toolchain.cxx && !process::find_program("cl");
    if (fresh && !visual_studio) {
        // Ninja from PATH or managed by cx; without it, CMake's default generator.
        auto ninja = provision::locate(provision::Tool::Ninja);
        if (!ninja) {
            return forward_error(ninja);
        }
        if (*ninja) {
            args.insert(args.begin() + 1,
                        {"-G", "Ninja", "-DCMAKE_MAKE_PROGRAM=" + (*ninja)->program.generic_string()});
        }
    }
    if (!fresh && previous && *previous == stamp) {
        return {};
    }
    return run_quietly(args, "CMake configure").and_then([&] { return fs::write_file(stamp_path, stamp); });
}

/// Package roots and names, to attribute compiler diagnostics.
using PackageRoots = std::vector<std::pair<path, std::string>>;

Result<void> compile(const path &build_dir, unsigned jobs, const Profile &profile, bool default_build,
                     const std::vector<std::string> &targets, const PackageRoots &roots) {
    // `--config` picks the configuration of multi-config generators (Visual Studio,
    // Xcode); single-config generators ignore it.
    std::vector<std::string> args{cmake_program(),
                                  "--build",
                                  build_dir.string(),
                                  "--parallel",
                                  std::to_string(jobs),
                                  "--config",
                                  std::string{profile.cmake_build_type()}};
    // A progress bar on a terminal, JSON diagnostics with --message-format json, and
    // otherwise the build tool's output unchanged (see build_output.hpp).
    const bool bar = !term::verbose() && !term::quiet() && term::is_interactive(term::Stream::Err);
    const bool json = messages::json_mode();
    const auto run = [&](const std::vector<std::string> &argv) -> Result<void> {
        if (!bar && !json) {
            return process::run_checked(argv, {.stdout_to_stderr = true}).transform([](const process::Output &) {});
        }
        BuildOutput output{bar, json, roots};
        auto result = process::run_checked(argv, {.on_output = [&](std::string_view chunk) { output.feed(chunk); }});
        output.finish(result.has_value());
        return std::move(result).transform([](const process::Output &) {});
    };
    // The default build first, then the targets outside it, in one more call.
    auto built = default_build ? run(args) : Result<void>{};
    return std::move(built).and_then([&]() -> Result<void> {
        if (targets.empty()) {
            return {};
        }
        args.emplace_back("--target");
        args.insert(args.end(), targets.begin(), targets.end());
        return run(args);
    });
}

/// Dependencies from registries or git that run their own code while building
/// ([[generate]] or build.cmake) are pointed out once per version, like install
/// scripts in other package managers.
void note_build_scripts(const Resolution &resolution) {
    auto cache = fs::cache_dir();
    if (!cache) {
        return;
    }
    const auto seen_file = *cache / "build-scripts-seen.txt";
    auto seen = fs::exists(seen_file) ? fs::read_file(seen_file).value_or("") : std::string{};
    bool changed = false;
    for (const auto &pkg : resolution.packages) {
        const auto kind = pkg.declaration.kind;
        if (!pkg.manifest || !pkg.manifest->has_build_scripts() ||
            (kind != Dependency::Kind::Registry && kind != Dependency::Kind::Git)) {
            continue;
        }
        const auto *locked = resolution.lockfile.find(pkg.name);
        const auto key = std::format("{} {} {}\n", pkg.name, pkg.version ? pkg.version->to_string() : "",
                                     locked != nullptr ? locked->source : "");
        if (seen.find(key) != std::string::npos) {
            continue;
        }
        term::note(std::format("dependency `{}` v{} runs code of its own while it builds ({}); review it if you don't "
                               "trust its source",
                               pkg.name, pkg.version ? pkg.version->to_string() : "?",
                               pkg.manifest->generators.empty() ? "build.cmake" : "[[generate]]"));
        seen += key;
        changed = true;
    }
    if (changed) {
        (void)fs::write_file(seen_file, seen);
    }
}

/// The files a member's library is built as, by platform naming rules.
std::vector<path> library_files(const path &output_dir, const Manifest &m) {
    const auto id = to_identifier(m.name);
    std::vector<path> out;
    const bool shared = m.library_kind != LibraryKind::Static;
    const bool both = m.library_kind == LibraryKind::Both;
#ifdef _WIN32
    if (!shared || both) {
        out.push_back(output_dir / (id + (both ? "_static.lib" : ".lib")));
    }
    if (shared) {
        out.push_back(output_dir / (id + ".dll"));
    }
#else
    if (!shared || both) {
        out.push_back(output_dir / ("lib" + id + ".a"));
    }
    if (shared) {
#ifdef __APPLE__
        out.push_back(output_dir / ("lib" + id + ".dylib"));
#else
        out.push_back(output_dir / ("lib" + id + ".so"));
#endif
    }
#endif
    return out;
}

/// {"reason":"artifact",...} for each file a member's build produced.
void emit_artifacts(const BuiltPackage &p, const path &output_dir, const BuildOptions &options) {
    const auto emit = [&](std::string_view kind, std::string_view name, const path &file) {
        if (!fs::exists(file)) {
            return;
        }
        auto msg = messages::message("artifact");
        msg.set("package", p.manifest.name);
        msg.set("kind", kind);
        msg.set("name", name);
        msg.set("path", file.generic_string());
        messages::emit(msg);
    };
    if (p.layout.compiles_library()) {
        for (const auto &file : library_files(output_dir, p.manifest)) {
            emit("lib", p.manifest.name, file);
        }
    }
    for (const auto &t : p.layout.targets) {
        const bool wanted = t.kind == Target::Kind::Bin ||
                            (t.kind == Target::Kind::Example && options.build_examples) ||
                            (t.kind == Target::Kind::Bench && options.build_benches) ||
                            (t.kind == Target::Kind::Fuzz && options.build_fuzz);
        if (wanted && features_enabled(t, p.features)) {
            emit(t.kind == Target::Kind::Bin ? std::string_view{"bin"} : to_string(t.kind), t.name,
                 executable_path(output_dir, t));
        }
    }
}

/// Targets whose `required-features` are not enabled are not built; say so.
void note_skipped(const PackageLayout &layout, const std::vector<std::string> &features, const BuildOptions &options) {
    for (const auto &t : layout.targets) {
        const bool requested = t.kind == Target::Kind::Bin || (t.kind == Target::Kind::Test && options.build_tests) ||
                               (t.kind == Target::Kind::Example && options.build_examples) ||
                               (t.kind == Target::Kind::Bench && options.build_benches) ||
                               (t.kind == Target::Kind::Fuzz && options.build_fuzz);
        if (!requested || features_enabled(t, features)) {
            continue;
        }
        std::string list;
        for (const auto &f : t.required_features) {
            list += (list.empty() ? "" : ",") + f;
        }
        term::note(std::format("skipping {} `{}`: it requires `--features {}`", to_string(t.kind), t.name, list));
    }
}

} // namespace

/// Cross builds with build-dependencies (roadmap 25): builds their binaries for the host
/// in `target/host/<profile>/`, and returns the `-D` arguments that pass them to the
/// target build. Without `--target`, both are the same build and this does nothing.
Result<std::vector<std::string>> build_host_tools(const Resolution &resolution, const Manifest &manifest,
                                                  const Profile &profile, const Toolchain &toolchain, unsigned jobs) {
    std::vector<std::string> args;
    const auto tools = build_tools(resolution);
    if (!toolchain.triple || tools.empty()) {
        return args;
    }
    auto host = resolve_toolchain(manifest, config::current(), std::nullopt);
    if (!host) {
        return forward_error(host);
    }
    const auto source_dir = manifest.target_dir() / "cx" / "host";
    const auto output_dir = manifest.target_dir() / "host" / profile.name;
    const auto build_dir = output_dir / "build";
    std::vector<std::string> targets;
    for (const auto &name : tools) {
        const auto *pkg = resolution.find(name);
        if (pkg == nullptr || !pkg->manifest) {
            return fail("build-dependency `{}` must be a cx package with binaries", name);
        }
        auto layout = scan_layout(*pkg->manifest);
        if (!layout) {
            return forward_error(layout);
        }
        for (const auto *t : layout->of(Target::Kind::Bin)) {
            targets.push_back(executable_target(name, *t));
#ifdef _WIN32
            const std::string_view exe = ".exe";
#else
            const std::string_view exe;
#endif
            args.push_back(std::format("-D{}={}{}", host_bin_variable(name, t->name),
                                       (build_dir / kToolsDir / name / t->name).generic_string(), exe));
        }
    }
    term::status("Compiling", "build-dependencies for the host ({})", output_dir.string());
    return generate_host_cmake(resolution)
        .and_then([&](const std::string &text) { return fs::write_if_changed(source_dir / "CMakeLists.txt", text); })
        .and_then([&](bool) { return foreign::prepare(resolution, *host, manifest.target_dir(), true); })
        .and_then([&](const std::vector<std::string> &foreign_args) {
            return configure(source_dir, build_dir, output_dir, profile, *host, "", foreign_args);
        })
        .and_then([&] {
            PackageRoots roots;
            for (const auto &pkg : resolution.packages) {
                if (!pkg.is_external()) {
                    roots.emplace_back(pkg.source_dir, pkg.name);
                }
            }
            return compile(build_dir, jobs, profile, false, targets, roots);
        })
        .transform([&] { return std::move(args); });
}

Result<path> generate(const Resolution &resolution) {
    const auto dir = resolution.root.target_dir() / "cx";
    return generate_cmake(resolution)
        .and_then([&](const std::string &text) { return fs::write_if_changed(dir / "CMakeLists.txt", text); })
        .transform([&](bool) { return dir; });
}

std::vector<std::string> member_targets(const BuiltPackage &package, const BuildOptions &options, bool workspace) {
    std::vector<std::string> out;
    const auto &m = package.manifest;
    // A header-only library has nothing to build.
    if (package.layout.compiles_library()) {
        out.push_back(library_target(m.name));
        if (m.library_kind == LibraryKind::Both) {
            out.push_back(library_target(m.name) + "_shared");
        }
    }
    for (const auto &t : package.layout.targets) {
        const bool wanted = t.kind == Target::Kind::Bin || (t.kind == Target::Kind::Test && options.build_tests) ||
                            (t.kind == Target::Kind::Example && options.build_examples) ||
                            (t.kind == Target::Kind::Bench && options.build_benches) ||
                            (t.kind == Target::Kind::Fuzz && options.build_fuzz);
        if (wanted && features_enabled(t, package.features)) {
            out.push_back(executable_target(m.name, t, workspace));
        }
    }
    return out;
}

Result<BuildResult> build(const Manifest &manifest, const BuildOptions &options) {
    const auto start = std::chrono::steady_clock::now();
    auto resolved_profile = resolve_profile(manifest, options.profile);
    if (!resolved_profile) {
        return forward_error(resolved_profile);
    }
    resolved_profile->coverage_all = resolved_profile->coverage && options.coverage_dependencies;
    const Profile profile = std::move(*resolved_profile);
    // `--locked` never downloads anything new, a managed compiler included.
    auto resolved_toolchain =
        resolve_toolchain(manifest, config::current(), options.platform,
                          options.resolve.locked ? compilers::Fetch::CachedOnly : compilers::Fetch::Download);
    if (!resolved_toolchain) {
        return forward_error(resolved_toolchain);
    }
    const Toolchain toolchain = std::move(*resolved_toolchain);
    const auto output_dir = toolchain.output_dir(manifest.target_dir(), profile.name);
    const auto build_dir = output_dir / "build";
    const unsigned jobs = options.jobs.value_or(std::max(1U, std::thread::hardware_concurrency()));
    const bool workspace = manifest.is_workspace_resolution();

    return require_cmake()
        .and_then([&] { return workspace ? Result<void>{} : check_buildable(manifest); })
        .and_then([&] { return resolve(manifest, options.resolve); })
        .transform([&](Resolution resolution) {
            if (messages::json_mode()) {
                messages::emit(messages::resolved(resolution));
            }
            return resolution;
        })
        .and_then([&](Resolution resolution) -> Result<BuildResult> {
            // The packages whose targets this build is about.
            std::vector<BuiltPackage> packages;
            if (!workspace) {
                auto layout = scan_layout(manifest);
                if (!layout) {
                    return forward_error(layout);
                }
                add_generated_sources(*layout, manifest, generated_dir(manifest.target_dir(), manifest.name));
                packages.push_back({manifest, std::move(*layout), resolution.root_features});
            } else {
                for (const auto &pkg : resolution.packages) {
                    const bool member = std::ranges::contains(manifest.workspace_members, pkg.name);
                    if (!member || (options.package && *options.package != pkg.name)) {
                        continue;
                    }
                    auto layout = scan_layout(*pkg.manifest);
                    if (!layout) {
                        return forward_error(layout);
                    }
                    add_generated_sources(*layout, *pkg.manifest, generated_dir(manifest.target_dir(), pkg.name));
                    packages.push_back({*pkg.manifest, std::move(*layout), pkg.features});
                }
                std::ranges::sort(packages, {}, [](const BuiltPackage &p) { return p.manifest.name; });
            }
            note_build_scripts(resolution);
            // `-p`: only that member's targets (CMake builds what they need); otherwise
            // the default build plus the requested groups.
            const bool qualify = manifest.workspace_members.size() > 1;
            std::vector<std::string> targets = options.targets;
            if (options.check_only) {
                targets = {std::string{kCheckTarget}};
            } else if (options.package) {
                for (const auto &p : packages) {
                    auto own = member_targets(p, options, qualify);
                    targets.insert(targets.end(), own.begin(), own.end());
                }
            } else {
                if (options.build_tests) {
                    targets.emplace_back(kTestsTarget);
                }
                if (options.build_examples) {
                    targets.emplace_back(kExamplesTarget);
                }
                if (options.build_benches) {
                    targets.emplace_back(kBenchesTarget);
                }
                if (options.build_fuzz) {
                    targets.emplace_back(kFuzzTarget);
                }
            }
            return generate(resolution)
                .and_then([&](const path &source_dir) {
                    if (packages.size() == 1) {
                        const auto &m = packages.front().manifest;
                        term::status(options.check_only ? "Preparing" : "Compiling", "{} v{} ({})", m.name, m.version,
                                     m.root.string());
                    } else {
                        term::status(options.check_only ? "Preparing" : "Compiling", "workspace with {} members ({})",
                                     packages.size(), manifest.root.string());
                    }
                    auto host_args = build_host_tools(resolution, manifest, profile, toolchain, jobs);
                    if (!host_args) {
                        return Result<void>{std::unexpected(host_args.error())};
                    }
                    // vcpkg ports, make and SCons for dependencies with other build systems.
                    auto foreign_args = foreign::prepare(resolution, toolchain, manifest.target_dir());
                    if (!foreign_args) {
                        return Result<void>{std::unexpected(foreign_args.error())};
                    }
                    host_args->insert(host_args->end(), foreign_args->begin(), foreign_args->end());
                    return configure(source_dir, build_dir, output_dir, profile, toolchain,
                                     options.install_lib.value_or(""), *host_args)
                        .and_then([&]() -> Result<void> {
                            // Roadmap 26: compiled dependencies from the remote artifact store. CMake
                            // decided what to import while configuring, so configure again if any came.
                            auto store = artifact_store::settings();
                            if (!store) {
                                return forward_error(store);
                            }
                            if (!*store || artifact_store::fetch(**store, artifact_store::listed(build_dir)) == 0) {
                                return {};
                            }
                            (void)fs::remove_file(build_dir / "cx-configure.stamp");
                            return configure(source_dir, build_dir, output_dir, profile, toolchain,
                                             options.install_lib.value_or(""), *host_args);
                        })
                        .transform([&] {
                            // Roadmap 27: before compiling, so editors have the flags even when
                            // the build then fails on a compile error.
                            compile_commands::update(manifest.root, manifest.target_dir(), build_dir);
                        });
                })
                .and_then([&] {
                    if (options.package && targets.empty()) {
                        return Result<void>{}; // e.g. a header-only member: nothing to compile
                    }
                    PackageRoots roots;
                    for (const auto &pkg : resolution.packages) {
                        if (!pkg.is_external()) {
                            roots.emplace_back(pkg.source_dir, pkg.name);
                        }
                    }
                    if (!workspace) {
                        roots.emplace_back(manifest.root, manifest.name);
                    }
                    auto compiled = compile(build_dir, jobs, profile, !options.package && !options.check_only, targets, roots);
                    if (!compiled && messages::json_mode()) {
                        auto done = messages::message("build-finished");
                        done.set("success", false);
                        messages::emit(done);
                    }
                    return compiled;
                })
                .and_then([&]() -> Result<void> {
                    // Upload what was compiled here and the store doesn't have yet.
                    auto store = artifact_store::settings();
                    if (!store) {
                        return forward_error(store);
                    }
                    if (*store && !options.check_only) {
                        return artifact_store::store(**store, artifact_store::listed(build_dir))
                            .transform([](std::size_t) {});
                    }
                    return {};
                })
                .transform([&] {
                    for (const auto &p : packages) {
                        note_skipped(p.layout, p.features, options);
                        if (messages::json_mode()) {
                            emit_artifacts(p, output_dir, options);
                        }
                    }
                    // `cx check` reports when it has checked the sources, not here.
                    if (messages::json_mode() && !options.check_only) {
                        auto done = messages::message("build-finished");
                        done.set("success", true);
                        messages::emit(done);
                    }
                    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start);
                    if (!options.check_only) {
                        term::status("Finished", "`{}` profile [{}] in {:.2f}s", profile.name, profile.describe(),
                                     elapsed.count());
                    }
                    return BuildResult{
                        .resolution = std::move(resolution),
                        .profile = profile,
                        .toolchain = toolchain,
                        .build_dir = build_dir,
                        .output_dir = output_dir,
                        .packages = std::move(packages),
                    };
                });
        });
}

} // namespace cx
