/**
 * @file build.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Configuring and building the generated CMake project, and the build's output files.
 */
#include "cx/buildsys/build.hpp"

#include "cx/buildsys/artifact_store.hpp"
#include "cx/buildsys/check.hpp"
#include "cx/buildsys/cmake_external.hpp"
#include "cx/formats/json.hpp"

#include "cx/buildsys/build_lock.hpp"
#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/build_output.hpp"
#include "cx/buildsys/build_script.hpp"
#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/compile_commands.hpp"
#include "cx/buildsys/firmware.hpp"
#include "cx/buildsys/foreign.hpp"
#include "cx/buildsys/ninja_gen.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/buildsys/reproducible.hpp"
#include "cx/buildsys/std_module.hpp"
#include "cx/cli/messages.hpp"
#include "cx/config/config.hpp"
#include "cx/project/cfg.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <optional>
#include <print>
#include <ranges>
#include <set>
#include <thread>
#include <utility>
#include <variant>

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
    if (manifest.cmake_build) {
        return fail("`{}` sets `build = \"cmake\"`: its own CMakeLists.txt builds it, and cx only provides the "
                    "dependencies. Configure it with `cmake --preset cx` (written by `cx init --cmake-preset`), or "
                    "`cmake -DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=$(cx cmake-provider) ...`",
                    manifest.name);
    }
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

#ifdef _WIN32
/// Whether a build directory uses Ninja, or will: the generator is chosen by the first configure.
bool uses_ninja(const path& build_dir) {
    const auto cache = build_dir / "CMakeCache.txt";
    if (fs::exists(cache)) {
        return fs::read_file(cache).value_or("").find("CMAKE_GENERATOR:INTERNAL=Ninja") != std::string::npos;
    }
    const auto ninja = provision::locate(provision::Tool::Ninja);
    return ninja && ninja->has_value();
}
#endif

/** An environment variable, if it's set. */
std::optional<std::string> environment(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::optional<std::string>{value} : std::nullopt;
}

/**
 * The environment variables CMake initializes a language's flags (`CMAKE_<LANG>_FLAGS`) and the linker
 * flags (`CMAKE_<EXE|SHARED|MODULE>_LINKER_FLAGS`) from on its first configure.
 */
constexpr std::array kCMakeFlagVariables{"CFLAGS", "CXXFLAGS", "CUDAFLAGS", "HIPFLAGS", "LDFLAGS"};

/** What starts their lines in the configure stamp. */
constexpr std::string_view kEnvironmentLine = "environment ";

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
        std::format("-DCX_PROFILE_C_FLAGS={}", cmake_list(profile.c_flags)),
        std::format("-DCX_PROFILE_CXX_FLAGS={}", cmake_list(profile.cxx_flags)),
        std::format("-DCX_PROFILE_LINK_FLAGS={}", cmake_list(profile.link_flags)),
        // Build output goes to our stderr. Ninja pipes compiler output, so compilers
        // never see a terminal; tell them explicitly whether to color diagnostics.
        std::format("-DCMAKE_COLOR_DIAGNOSTICS={}", term::colors_enabled(term::Stream::Err) ? "ON" : "OFF"),
        std::format("-DCMAKE_COLOR_MAKEFILE={}", term::colors_enabled(term::Stream::Err) ? "ON" : "OFF"),
    };
    const auto toolchain_args = toolchain.cmake_args();
    args.insert(args.end(), toolchain_args.begin(), toolchain_args.end());
#ifdef _WIN32
    // With Ninja, CMake takes a `c++` or `g++` in PATH before MSVC; cx's order starts with MSVC.
    // The Visual Studio generators choose their own compiler and reject another one.
    // Without `--target`, a toolchain file is CMAKE_TOOLCHAIN_FILE's; the compilers it sets still win.
    if (!toolchain.cc && !toolchain.cxx && !toolchain.triple && uses_ninja(build_dir)) {
        const auto c = default_c_compiler();
        const auto cxx = default_cxx_compiler();
        if (c && cxx) {
            args.push_back("-DCMAKE_C_COMPILER=" + c->generic_string());
            args.push_back("-DCMAKE_CXX_COMPILER=" + cxx->generic_string());
        }
    }
#endif
    auto launcher = compiler_launcher();
    if (!launcher) {
        return forward_error(launcher);
    }
    // The artifact cache directory; empty turns it off (see cmake_gen.cpp).
    auto cache = fs::cache_dir();
    args.push_back("-DCX_ARTIFACT_CACHE=" +
                   (config::current().artifact_cache() && cache ? (*cache / "artifacts").generic_string() : ""));
    args.push_back("-DCX_INSTALL_LIB=" + install_lib);
    args.push_back("-DCMAKE_C_COMPILER_LAUNCHER=" + *launcher);
    args.push_back("-DCMAKE_CXX_COMPILER_LAUNCHER=" + *launcher);
    args.insert(args.end(), extra_args.begin(), extra_args.end());
    // The generator is fixed at first configure, so it is not part of the stamp.
    std::string stamp;
    for (const auto &arg : args) {
        stamp += arg + '\n';
    }
    // CMake reads these on a build tree's first configure only, so other values need a fresh cache (below).
    for (const char* name : kCMakeFlagVariables) {
        if (const auto value = environment(name); value && !value->empty()) {
            stamp += std::format("{}{}={}\n", kEnvironmentLine, name, *value);
        }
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
            for (std::string_view key : {"-DCMAKE_C_COMPILER=", "-DCMAKE_CXX_COMPILER=", "-DCMAKE_TOOLCHAIN_FILE=",
                                         "-DCMAKE_SYSROOT=", "-DCX_VCPKG_PREFIX=", "-DCX_CUDA_COMPILER="}) {
                if (line.starts_with(key)) {
                    out += std::string{line} + '\n';
                }
            }
            if (line.starts_with(kEnvironmentLine)) {
                out += std::string{line} + '\n';
            }
        }
        return out;
    };
    if (previous && !previous->empty() && toolchain_lines(*previous) != toolchain_lines(stamp)) {
        (void)fs::remove_file(build_dir / "CMakeCache.txt");
        (void)fs::remove_all(build_dir / "CMakeFiles");
    }
    const bool fresh = !fs::exists(build_dir / "CMakeCache.txt");
    // `compiler = "msvc"` where cx couldn't set up MSVC's environment (no `cl` in PATH): Ninja would not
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
    // A failed configure is a failed build (exit code 6), like a failed compile.
    return run_quietly(args, "CMake configure").transform_error(with_kind(ErrorKind::Build)).and_then([&] {
        return fs::write_file(stamp_path, stamp);
    });
}

/// Package roots and names, to attribute compiler diagnostics.
using PackageRoots = std::vector<std::pair<path, std::string>>;

/**
 * @brief Whether `[[generate]]` steps need a build of their own before the sources.
 *
 * With cl, Ninja records the headers a source includes relative to the build tree, while the build
 * names a generated one by its absolute path. To Ninja these are two files, and it looks at the
 * included one before the generator rewrites it: the sources would only be compiled again by the
 * next build.
 */
bool generators_first() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

/** The `--timings` collector of the build, when there is one. */
using MaybeCollector = std::optional<std::reference_wrapper<timings::Collector>>;

Result<void> compile(const path& build_dir, unsigned jobs, const Profile& profile, bool default_build,
                     const std::vector<std::string>& targets, const PackageRoots& roots,
                     MaybeCollector collector = std::nullopt,
                     const std::vector<std::pair<std::string, std::string>>& env = {},
                     const std::optional<path>& ninja = std::nullopt) {
    // `--config` picks the configuration of multi-config generators (Visual Studio,
    // Xcode); single-config generators ignore it. The Ninja backend runs Ninja itself.
    std::vector<std::string> args = ninja ? std::vector<std::string>{ninja->string(), "-j", std::to_string(jobs)}
                                          : std::vector<std::string>{cmake_program(),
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
    const auto invoke = [&](const std::vector<std::string>& argv) -> Result<void> {
        // Ninja runs in its build tree (`-C` would print "Entering directory").
        const auto cwd = ninja ? std::optional<path>{build_dir} : std::nullopt;
        if (!bar && !json) {
            return process::run_checked(argv, {.cwd = cwd, .stdout_to_stderr = true, .env = env})
                .transform([](const process::Output&) {});
        }
        BuildOutput output{bar, json, roots};
        auto result = process::run_checked(
            argv, {.cwd = cwd, .on_output = [&](std::string_view chunk) { output.feed(chunk); }, .env = env});
        output.finish(result.has_value());
        return std::move(result).transform([](const process::Output &) {});
    };
    // Each `cmake --build` is a new Ninja, whose log times start at zero.
    const auto run = [&](const std::vector<std::string> &argv) -> Result<void> {
        if (collector) {
            collector->get().before_build(build_dir);
        }
        auto result = invoke(argv);
        if (collector) {
            collector->get().after_build(build_dir);
        }
        return result;
    };
    // The default build first, then the targets outside it, in one more call.
    auto built = default_build ? run(args) : Result<void>{};
    return std::move(built)
        .and_then([&]() -> Result<void> {
            if (targets.empty()) {
                return {};
            }
            if (!ninja) {
                args.emplace_back("--target");
            }
            args.insert(args.end(), targets.begin(), targets.end());
            return run(args);
        })
        .transform_error(with_kind(ErrorKind::Build));
}

/**
 * check::module_map_targets() of a CMake build tree; none when its generator isn't Ninja (no other generator has
 * them).
 */
std::vector<std::string> module_map_targets(const path& build_dir, const std::set<path>& files) {
    const auto text = fs::read_file(build_dir / "compile_commands.json");
    if (!text || !text->contains(".modmap") || !fs::is_regular_file(build_dir / "build.ninja")) {
        return {};
    }
    return check::parse_compile_commands(*text)
        .transform([&](const auto& commands) { return check::module_map_targets(commands, files); })
        .value_or(std::vector<std::string>{});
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
        const auto script = pkg.manifest->build_script_file();
        term::note(std::format("dependency `{}` v{} runs code of its own while it builds ({}); review it if you don't "
                               "trust its source",
                               pkg.name, pkg.version ? pkg.version->to_string() : "?",
                               script                             ? script->filename().string()
                               : pkg.manifest->generators.empty() ? "build.cmake"
                                                                  : "[[generate]]"));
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
void emit_artifacts(const BuiltPackage &p, const path &output_dir, const path &build_dir, const Profile &profile,
                    bool qualify_tests, const BuildOptions &options) {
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
        // `--example <NAME>` builds one example by its target.
        const auto named = [&] {
            return std::ranges::contains(options.targets, executable_target(p.manifest.name, t));
        };
        const bool wanted = t.kind == Target::Kind::Bin || (t.kind == Target::Kind::Test && options.build_tests) ||
                            (t.kind == Target::Kind::Example && (options.build_examples || named())) ||
                            (t.kind == Target::Kind::Bench && options.build_benches) ||
                            (t.kind == Target::Kind::Fuzz && options.build_fuzz);
        if (!wanted || !features_enabled(t, p.features)) {
            continue;
        }
        if (t.kind == Target::Kind::Test) {
            emit(to_string(t.kind), t.name,
                 test_program_path(build_dir, profile, p.manifest.name, t, qualify_tests));
        } else {
            emit(t.kind == Target::Kind::Bin ? std::string_view{"bin"} : to_string(t.kind), t.name,
                 executable_path(output_dir, t));
        }
    }
}

/// cx's cache directory, if it can be found (a reproducible build maps it to `/cx`).
std::optional<path> cache_dir_or_none() {
    auto dir = fs::cache_dir();
    return dir ? std::optional<path>{*dir} : std::nullopt;
}

/// The binaries and libraries a build made for its packages: what `cx-outputs.sha256` lists.
std::vector<path> built_outputs(const std::vector<BuiltPackage>& packages, const path& output_dir,
                                const BuildOptions& options) {
    std::vector<path> out;
    for (const auto& p : packages) {
        if (p.layout.compiles_library()) {
            for (const auto& file : library_files(output_dir, p.manifest)) {
                out.push_back(file);
            }
        }
        for (const auto& t : p.layout.targets) {
            const bool wanted = t.kind == Target::Kind::Bin ||
                                (t.kind == Target::Kind::Example && options.build_examples) ||
                                (t.kind == Target::Kind::Bench && options.build_benches);
            if (wanted && features_enabled(t, p.features)) {
                out.push_back(executable_path(output_dir, t));
            }
        }
    }
    std::erase_if(out, [](const path& file) { return !fs::is_regular_file(file); });
    std::ranges::sort(out);
    return out;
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

/// Which package each output of the build belongs to, from the generated CMake's names.
timings::Attribution attribution(const Resolution &resolution, const std::vector<BuiltPackage> &packages,
                                 bool qualify) {
    timings::Attribution out;
    for (const auto &pkg : resolution.packages) {
        if (pkg.is_external()) {
            continue;
        }
        out.targets.emplace_back(library_target(pkg.name), pkg.name);
        out.files.emplace(to_identifier(pkg.name), pkg.name);
    }
    for (const auto &p : packages) {
        const auto &name = p.manifest.name;
        // The root package isn't one of the resolution's packages.
        out.targets.emplace_back(library_target(name), name);
        out.files.emplace(to_identifier(name), name);
        out.targets.emplace_back(qualify ? "cx_test_" + to_identifier(name) : std::string{"cx_test"}, name);
        for (const auto &t : p.layout.targets) {
            out.files.emplace(executable_path("", t).filename().replace_extension().string(), name);
        }
    }
    return out;
}

/// `--timings=trace`: sums the `-ftime-trace` files of the root's (the members') compiles.
timings::Trace read_traces(const std::vector<timings::Unit> &units, const std::vector<BuiltPackage> &packages,
                           const path &build_dir) {
    std::map<std::string, timings::TraceItem> headers;
    std::map<std::string, timings::TraceItem> instantiations;
    timings::Trace trace;
    for (const auto &u : units) {
        const bool own = std::ranges::any_of(packages, [&](const BuiltPackage &p) { return p.manifest.name == u.package; });
        const auto file = timings::trace_file(build_dir / u.output);
        if (!own || !u.compile || !fs::exists(file)) {
            continue;
        }
        auto text = fs::read_file(file);
        if (text && timings::add_trace(*text, headers, instantiations)) {
            ++trace.files;
        }
    }
    trace.headers = timings::slowest(headers, 25);
    trace.instantiations = timings::slowest(instantiations, 25);
    return trace;
}

/// Writes the `--timings` report, and with `--timings=json` a `timing-info` message per package.
Result<void> report_timings(const timings::Collector &collector, const timings::Options &options,
                            const Resolution &resolution, const std::vector<BuiltPackage> &packages,
                            const Manifest &manifest, const Profile &profile, unsigned jobs, const path &build_dir) {
    timings::Report report{.profile = profile.name,
                           .jobs = jobs,
                           .total = collector.now(),
                           .phases = collector.phases(),
                           .units = timings::units(collector, attribution(resolution, packages,
                                                                          manifest.workspace_members.size() > 1)),
                           .ninja = collector.saw_ninja() || fs::exists(build_dir / "build.ninja"),
                           .trace = std::nullopt};
    if (!report.ninja) {
        term::warn("`--timings` shows only cx's phases: the build doesn't use Ninja (install Ninja and run `cx "
                   "clean` to change generators)");
    }
    if (options.trace) {
        report.trace = read_traces(report.units, packages, build_dir);
        if (report.trace->files == 0 && report.ninja) {
            term::warn("`--timings=trace` found no `-ftime-trace` files: they need Clang (and no compiler cache "
                       "hit); see `toolchain.compiler`");
        }
    }
    if (options.json && messages::json_mode()) {
        for (const auto &p : timings::packages(report)) {
            auto msg = messages::message("timing-info");
            msg.set("package", p.package);
            if (const auto *pkg = resolution.find(p.package); pkg != nullptr && pkg->version) {
                msg.set("version", pkg->version->to_string());
            } else if (const auto it = std::ranges::find(packages, p.package,
                                                         [](const BuiltPackage &b) { return b.manifest.name; });
                       it != packages.end()) {
                msg.set("version", it->manifest.version);
            }
            msg.set("units", p.units);
            // Milliseconds are all Ninja measures.
            const auto ms = [](double seconds) { return std::round(seconds * 1000) / 1000; };
            msg.set("duration", ms(p.duration));
            msg.set("start", ms(p.start));
            msg.set("end", ms(p.end));
            messages::emit(msg);
        }
    }
    const auto title = manifest.is_workspace_resolution() ? manifest.root.filename().string() : manifest.name;
    return timings::write_report(report, title, manifest.target_dir()).transform([&](const path &file) {
        term::status("Timing", "report saved to {}", file.string());
    });
}

/// The flags a build compiles every package with that may change the standard library module.
std::vector<std::string> std_module_flags(const Resolution& resolution, const Profile& profile) {
    // CXXFLAGS reaches every compile (`-D_GLIBCXX_ASSERTIONS`, `-fno-exceptions`), so the module needs it too.
    auto flags = check::split_command(environment("CXXFLAGS").value_or(""), false);
    if (!profile.sanitizers.empty()) {
        std::string list;
        for (const auto& s : profile.sanitizers) {
            list += (list.empty() ? "" : ",") + s;
        }
        flags.push_back("-fsanitize=" + list);
    }
    for (const auto& d : profile.defines) {
        flags.push_back("-D" + d);
    }
    flags.insert(flags.end(), profile.flags.begin(), profile.flags.end());
    flags.insert(flags.end(), profile.cxx_flags.begin(), profile.cxx_flags.end());
    const auto add = [&](const Manifest& m) {
        for (const auto& d : m.build.defines) {
            flags.push_back("-D" + d);
        }
        flags.insert(flags.end(), m.build.flags.begin(), m.build.flags.end());
        flags.insert(flags.end(), m.build.cxx_flags.begin(), m.build.cxx_flags.end());
    };
    if (!resolution.root.is_workspace_resolution()) {
        add(resolution.root);
    }
    for (const auto& pkg : resolution.packages) {
        if (pkg.manifest && std::ranges::contains(resolution.root.workspace_members, pkg.name)) {
            add(*pkg.manifest);
        }
    }
    return flags;
}

/// `import std`: asks the C++ compiler what it is, finds its standard library's module sources
/// and, where the generated CMake reads a prebuilt BMI (Clang), builds it in the cache. Returns
/// the `-D` arguments that tell the generated CMake where `std` comes from (none without
/// `import-std`). The compiler is passed to CMake explicitly, so both ask the same one.
Result<std::vector<std::string>> prepare_std_module(const Resolution& resolution, Toolchain& toolchain,
                                                    const Profile& profile) {
    std::vector<std::reference_wrapper<const Manifest>> users;
    if (!resolution.root.is_workspace_resolution() && resolution.root.import_std) {
        users.emplace_back(resolution.root);
    }
    for (const auto& pkg : resolution.packages) {
        if (pkg.manifest && pkg.manifest->import_std) {
            users.emplace_back(*pkg.manifest);
        }
    }
    if (users.empty()) {
        return std::vector<std::string>{};
    }
    int standard = 0;
    for (const auto& m : users) {
        standard = std::max(standard, m.get().standard);
    }
    if (!toolchain.cxx) {
        auto found = default_cxx_compiler();
        if (!found) {
            return fail("`{}` sets `import-std = true`, but there is no C++ compiler in PATH; install one, or set "
                        "`[toolchain] compiler = \"clang@22\"`",
                        users.front().get().name);
        }
        toolchain.cxx = std::move(*found);
        toolchain.cxx_key = "PATH";
    }
    const auto flags = std_module_flags(resolution, profile);
    const bool cross = toolchain.toolchain_file.has_value() || !toolchain.cmake_defines.empty();
    const auto user = users.front().get().name;
    return std_module::probe(*toolchain.cxx, flags)
        .and_then([&](const std_module::Compiler& compiler) -> Result<std::vector<std::string>> {
            auto supported = std_module::check_supported(compiler);
            if (!supported) {
                return std::unexpected(
                    Error{std::format("package `{}` sets `import-std = true`: {}", user, supported.error().message())});
            }
            return std_module::find_sources(compiler, flags)
                .and_then([&](const std::vector<std_module::Module>& modules) -> Result<std::vector<std::string>> {
                    const std_module::Request request{.compiler = compiler, .standard = standard, .flags = flags};
                    // GCC gets the BMIs from this program (`cx __gcc-mapper`), so its paths matter.
                    const auto self = process::current_executable();
                    const auto cache = std_module::cache_root();
                    std::vector<path> paths;
                    if (self && cache) {
                        paths = {*self, *cache, resolution.root.root};
                        for (const auto& pkg : resolution.packages) {
                            paths.push_back(pkg.source_dir);
                        }
                    }
                    if (!std_module::cmake_uses_cache(compiler, cross, paths)) {
                        return std_module::cmake_args(request, modules, std::nullopt);
                    }
                    return std_module::ensure(request, modules).transform([&](const std_module::Built& built) {
                        return std_module::cmake_args(request, modules, built, self.value_or(path{}));
                    });
                });
        });
}

/// `Size` lines (and `firmware-size` messages) for the members' programs of a firmware build.
void report_sizes(const std::vector<BuiltPackage>& packages, const path& output_dir) {
    for (const auto& p : packages) {
        for (const auto* t : p.layout.of(Target::Kind::Bin)) {
            if (!features_enabled(*t, p.features)) {
                continue;
            }
            const auto file = executable_path(output_dir, *t);
            auto size =
                fs::read_file(file).and_then([](const std::string& bytes) { return firmware::elf_size(bytes); });
            if (!size) {
                continue; // not built, or not ELF
            }
            term::status("Size", "{}: text {} B, data {} B, bss {} B (flash {} B, RAM {} B)", t->name, size->text,
                         size->data, size->bss, size->text + size->data, size->data + size->bss);
            if (messages::json_mode()) {
                auto msg = messages::message("firmware-size");
                msg.set("package", p.manifest.name);
                msg.set("name", t->name);
                msg.set("path", file.generic_string());
                msg.set("text", static_cast<std::int64_t>(size->text));
                msg.set("data", static_cast<std::int64_t>(size->data));
                msg.set("bss", static_cast<std::int64_t>(size->bss));
                messages::emit(msg);
            }
        }
    }
}

/// What the Ninja backend builds with, once a build is known to fit it.
struct NinjaPlan {
    std::map<std::string, PackageLayout> layouts;
    std_module::Compiler cxx;
    std::optional<std_module::Compiler> cc;
    path ar;
    path ninja;
    /** What CMake made of a toolchain file (or `cmake-defines` cx can't translate), when the target has one. */
    std::optional<cmake_external::Toolchain> cmake_toolchain = std::nullopt;
};

/// The archiver: `ar`, or with LTO the one that understands the compiler's objects
/// (`gcc-ar`, `llvm-ar`), next to the compiler or in PATH.
std::optional<path> find_archiver(const std_module::Compiler& compiler, bool lto) {
    const auto major = compiler.version.substr(0, compiler.version.find('.'));
    std::error_code ec;
    const auto real = std::filesystem::canonical(compiler.program, ec);
    const auto dir = (ec ? compiler.program : real).parent_path();
    std::vector<std::string> names;
    if (compiler.kind == std_module::Kind::Msvc) {
        // lib.exe sits next to cl.exe.
        if (fs::is_regular_file(dir / "lib.exe")) {
            return dir / "lib.exe";
        }
        return process::find_program("lib");
    }
    if (compiler.kind == std_module::Kind::Gcc) {
        names = lto ? std::vector<std::string>{"gcc-ar-" + major, "gcc-ar"} : std::vector<std::string>{"ar", "gcc-ar"};
    } else if (compiler.kind == std_module::Kind::AppleClang) {
        // Xcode's ar reads LTO bitcode through libLTO, as CMake uses it; Xcode has no llvm-ar, and
        // another LLVM's may not read Apple's bitcode.
        names = {"ar"};
    } else {
        names = lto ? std::vector<std::string>{"llvm-ar", "llvm-ar-" + major}
                    : std::vector<std::string>{"llvm-ar", "llvm-ar-" + major, "ar"};
    }
    for (const auto& name : names) {
        if (fs::is_regular_file(dir / name)) {
            return dir / name;
        }
    }
    for (const auto& name : names) {
        if (auto found = process::find_program(name)) {
            return found;
        }
    }
    return std::nullopt;
}

/// The CMake project of a Ninja-backend build's dependencies cx doesn't build and of its toolchain
/// (cmake_gen's generate_external_cmake()), configured in `<build_dir>/cmake-deps/` with the
/// file-API queries, as the CMake backend would configure (cmake_external.hpp). Returns its build tree.
Result<path> configure_shim(const Resolution& resolution, const Profile& profile, const Toolchain& toolchain,
                            const BuildOptions& options, const path& build_dir, const path& output_dir,
                            const firmware::Settings& firmware) {
    const auto source_dir = build_dir / "cmake-deps" / "src";
    const auto deps_build = build_dir / "cmake-deps" / "build";
    std::vector<std::string> extra{
        std::format("-DCX_REPRODUCIBLE={}", profile.reproducible ? "ON" : "OFF"),
        std::format("-DCX_PREFIX_MAPS={}", profile.reproducible ? cmake_list(reproducible::prefix_maps(
                                                                      resolution.root.root, cache_dir_or_none()))
                                                                : std::string{})};
    const auto firmware_args = firmware::cmake_args(firmware);
    extra.insert(extra.end(), firmware_args.begin(), firmware_args.end());
    return require_cmake()
        .and_then([&] {
            // vcpkg ports, Conan and xmake packages, make, autoreconf, SCons and pkg-config.
            return foreign::prepare(resolution, toolchain, resolution.root.target_dir(), false, profile.name,
                                    profile.cmake_build_type(), options.resolve.locked);
        })
        .and_then([&](const std::vector<std::string>& foreign_args) {
            extra.insert(extra.end(), foreign_args.begin(), foreign_args.end());
            return generate_external_cmake(resolution);
        })
        .and_then([&](const std::string& text) { return fs::write_if_changed(source_dir / "CMakeLists.txt", text); })
        .and_then([&](bool changed) {
            // configure()'s stamp only knows the arguments; the reply must match the text.
            if (changed) {
                (void)fs::remove_file(deps_build / "cx-configure.stamp");
            }
            return cmake_external::request(deps_build);
        })
        .and_then([&] { return configure(source_dir, deps_build, output_dir, profile, toolchain, "", extra); })
        .transform([&] { return deps_build; });
}

/// The Ninja backend's plan for a build, or (second) why it can't build it.
Result<std::pair<std::optional<NinjaPlan>, std::string>> plan_ninja(const Resolution& resolution,
                                                                    const Profile& profile, const Toolchain& toolchain,
                                                                    const BuildOptions& options,
                                                                    const firmware::Settings& firmware) {
    using Plan = std::pair<std::optional<NinjaPlan>, std::string>;
    auto layouts = build_model::scan_layouts(resolution);
    if (!layouts) {
        return forward_error(layouts);
    }
    const ninja_gen::Request request{.install_lib = options.install_lib.has_value()};
    // Warnings wait for the backend that builds: CMake's plan, or prepare_ninja()'s.
    auto build_plan = build_model::plan(resolution, *layouts, {.unity = profile.unity, .warn = false});
    if (!build_plan) {
        return forward_error(build_plan);
    }
    if (auto reason = ninja_gen::unsupported(*build_plan, request)) {
        return Plan{std::nullopt, std::move(*reason)};
    }
    const auto platform = toolchain.triple ? cfg::from_triple(*toolchain.triple) : cfg::host();
    if (auto reason = ninja_gen::unsupported_for(*build_plan, platform)) {
        return Plan{std::nullopt, std::move(*reason)};
    }
    auto ninja = provision::locate(provision::Tool::Ninja);
    if (!ninja) {
        return forward_error(ninja);
    }
    if (!*ninja) {
        return Plan{std::nullopt, "Ninja isn't installed (see `tools.ninja`)"};
    }
    NinjaPlan plan{.layouts = std::move(*layouts), .cxx = {}, .cc = std::nullopt, .ar = {}, .ninja = (*ninja)->program};
    // A toolchain file is CMake code: CMake evaluates it in the dependencies' project, and its
    // compilers and flags replace cx's own (cmake_external::Toolchain).
    std::optional<path> toolchain_cxx = toolchain.cxx;
    std::optional<path> toolchain_cc = toolchain.cc;
    // So do the flag variables CMake starts CMAKE_<LANG>_FLAGS and the linker flags from (`LDFLAGS=-static`).
    const bool env_flags = std::ranges::any_of(kCMakeFlagVariables, [](const char* name) {
        const auto value = environment(name);
        return value && !value->empty();
    });
    if (toolchain.toolchain_file || env_flags ||
        std::holds_alternative<std::string>(ninja_gen::target_flags(toolchain.cmake_defines))) {
        const auto output_dir = toolchain.output_dir(resolution.root.target_dir(), profile.name);
        auto probed = configure_shim(resolution, profile, toolchain, options, output_dir / ninja_gen::kBuildDir,
                                     output_dir, firmware)
                          .and_then([](const path& dir) { return cmake_external::read_toolchain(dir); });
        if (!probed) {
            return forward_error(probed);
        }
        if (const auto cxx = probed->compilers.find(Language::Cxx); cxx != probed->compilers.end()) {
            toolchain_cxx = cxx->second;
        }
        if (const auto cc = probed->compilers.find(Language::C); cc != probed->compilers.end()) {
            toolchain_cc = cc->second;
        }
        plan.cmake_toolchain = std::move(*probed);
    }
    bool uses_c = false;
    bool uses_cxx = false;
    for (const auto& [name, layout] : plan.layouts) {
        const auto* pkg = resolution.find(name);
        const auto& m = pkg != nullptr && pkg->manifest ? *pkg->manifest : resolution.root;
        uses_c = uses_c || layout.uses_c || m.language == Language::C;
        uses_cxx = uses_cxx || layout.uses_cxx || m.language == Language::Cxx;
    }
    // Kept in the Ninja build tree between runs, as CMake keeps its compiler identification.
    const auto probes =
        toolchain.output_dir(resolution.root.target_dir(), profile.name) / ninja_gen::kBuildDir / "cx-compilers";
    const auto probe = [&](const std::optional<path>& given, std::optional<path> fallback,
                           std::string_view what) -> Result<std::variant<std_module::Compiler, std::string>> {
        const auto program = given ? given : fallback;
        if (!program) {
            return std::variant<std_module::Compiler, std::string>{
                std::format("there is no {} compiler in PATH", what)};
        }
        return std_module::probe(*program, {}, probes).transform([](std_module::Compiler c) {
            auto reason = ninja_gen::unsupported_compiler(c);
            return reason ? std::variant<std_module::Compiler, std::string>{std::move(*reason)}
                          : std::variant<std_module::Compiler, std::string>{std::move(c)};
        });
    };
    if (uses_cxx || !uses_c) {
        auto cxx = probe(toolchain_cxx, default_cxx_compiler(), "C++");
        if (!cxx) {
            return forward_error(cxx);
        }
        if (const auto* reason = std::get_if<std::string>(&*cxx)) {
            return Plan{std::nullopt, *reason};
        }
        plan.cxx = std::get<std_module::Compiler>(*cxx);
    }
    if (uses_c) {
        auto cc = probe(toolchain_cc, default_c_compiler(), "C");
        if (!cc) {
            return forward_error(cc);
        }
        if (const auto* reason = std::get_if<std::string>(&*cc)) {
            return Plan{std::nullopt, *reason};
        }
        plan.cc = std::get<std_module::Compiler>(*cc);
        if (!uses_cxx) {
            plan.cxx = *plan.cc; // only its kind and the link step matter
        } else if ((plan.cc->kind == std_module::Kind::Gcc) != (plan.cxx.kind == std_module::Kind::Gcc)) {
            return Plan{std::nullopt, std::format("the C compiler is {} and the C++ compiler {}", plan.cc->describe(),
                                                  plan.cxx.describe())};
        }
    }
    auto ar = find_archiver(plan.cxx, profile.lto);
    if (!ar) {
        return Plan{std::nullopt, profile.lto ? std::format("there is no archiver for {}'s LTO objects (`gcc-ar` or "
                                                            "`llvm-ar`)",
                                                            plan.cxx.describe())
                                              : std::string{"there is no `ar` in PATH"}};
    }
    plan.ar = std::move(*ar);
    if (auto reason = ninja_gen::unsupported_with(profile, plan.cxx)) {
        return Plan{std::nullopt, std::move(*reason)};
    }
    const auto modules = std::ranges::any_of(
        plan.layouts, [](const auto& entry) { return !entry.second.module_units.empty(); });
    if (modules) {
        if (auto reason = ninja_gen::unsupported_modules(plan.cxx)) {
            return Plan{std::nullopt, std::move(*reason)};
        }
    }
    // `[build.sycl]`: the C++ compiler must compile and link with -fsycl, as the generated CMake
    // checks; when it can't, CMake says so with what to use instead.
    const auto sycl = std::ranges::find_if(
        build_plan->targets, [](const build_model::PlannedTarget& t) { return t.settings.sycl && !t.skipped; });
    if (sycl != build_plan->targets.end()) {
        std::vector<std::string> argv{plan.cxx.program.string()};
        for (const auto& f : sycl->settings.flags) {
            if (f.origin == "[build.sycl]") {
                argv.push_back(f.value);
            }
        }
        const auto dir = toolchain.output_dir(resolution.root.target_dir(), profile.name) / ninja_gen::kBuildDir;
        const auto source = dir / "cx-sycl-check.cpp";
        if (auto written = fs::write_if_changed(source, "int main() { return 0; }\n"); !written) {
            return forward_error(written);
        }
        argv.insert(argv.end(), {source.string(), "-o", (dir / "cx-sycl-check").string()});
        const auto ran = process::run(argv, {.capture_stdout = true, .silence_stderr = true});
        if (!ran || !ran->ok()) {
            return Plan{std::nullopt, std::format("the C++ compiler ({}) doesn't accept -fsycl", plan.cxx.describe())};
        }
    }
    return Plan{std::move(plan), ""};
}

/// `build.backend`: the configuration's (or `CX_BUILD_BACKEND`), else the root cx.toml's, else "auto".
Result<std::pair<ninja_gen::Backend, std::string>> chosen_backend(const Manifest& root) {
    if (auto configured = config::current().build_backend()) {
        return ninja_gen::parse_backend(configured->first)
            .transform_error(context(std::format("in {}", configured->second)))
            .transform([&](ninja_gen::Backend b) { return std::pair{b, configured->second}; });
    }
    if (root.build.backend) {
        return ninja_gen::parse_backend(*root.build.backend).transform([&](ninja_gen::Backend b) {
            return std::pair{b, std::format("`build.backend` in `{}`", root.manifest_path().string())};
        });
    }
    return std::pair{ninja_gen::Backend::Auto, std::string{"the default `build.backend`"}};
}

/// Whether to build with Ninja directly: its plan, or nullopt for CMake.
Result<std::optional<NinjaPlan>> choose_backend(const Manifest& root, const Resolution& resolution,
                                                const Profile& profile, const Toolchain& toolchain,
                                                const BuildOptions& options, const firmware::Settings& firmware) {
    auto chosen = chosen_backend(root);
    if (!chosen) {
        return forward_error(chosen);
    }
    const auto& [backend, origin] = *chosen;
    if (backend == ninja_gen::Backend::CMake) {
        return std::optional<NinjaPlan>{};
    }
    return plan_ninja(resolution, profile, toolchain, options, firmware)
        .and_then([&](std::pair<std::optional<NinjaPlan>, std::string> plan) -> Result<std::optional<NinjaPlan>> {
            if (plan.first) {
                if (term::verbose() && backend == ninja_gen::Backend::Auto) {
                    term::note(std::format("building with the Ninja backend ({} is \"auto\")", origin));
                }
                return std::move(plan.first);
            }
            if (backend == ninja_gen::Backend::Ninja) {
                return fail("{} is \"ninja\", but this build can't use the Ninja backend: {}; set it to \"auto\" "
                            "(Ninja where it can) or \"cmake\"",
                            origin, plan.second);
            }
            if (term::verbose()) {
                term::note(std::format("building with CMake ({} is \"auto\"): {}", origin, plan.second));
            }
            return std::optional<NinjaPlan>{};
        });
}

/// `build.module-scan`: whether modules come from P1689 scans (true) or cx's textual scan.
Result<bool> p1689_scan(const Manifest& root) {
    std::string value = root.build.module_scan.value_or("text");
    std::string origin = std::format("`build.module-scan` in `{}`", root.manifest_path().string());
    if (auto configured = config::current().module_scan()) {
        value = configured->first;
        origin = configured->second;
    }
    if (value != "text" && value != "p1689") {
        return fail("{} is `{}`; it must be \"text\" or \"p1689\"", origin, value);
    }
    return value == "p1689";
}

/// Clang's `clang-scan-deps` for a compiler: next to it, else in PATH (versioned names first).
std::optional<path> find_scan_deps(const std_module::Compiler& cxx) {
    const auto major = cxx.version.substr(0, cxx.version.find('.'));
    for (const auto& name : {"clang-scan-deps-" + major, std::string{"clang-scan-deps"}}) {
        if (const auto beside = cxx.program.parent_path() / name; fs::is_regular_file(beside)) {
            return beside;
        }
    }
    for (const auto& name : {"clang-scan-deps-" + major, std::string{"clang-scan-deps"}}) {
        if (auto found = process::find_program(name)) {
            return found;
        }
    }
    return std::nullopt;
}

/// The Ninja backend: checks the compiler, prepares `import std`, and writes `build.ninja`,
/// `compile_commands.json`, the test list and the install list into `build_dir`.
/// `objcopy` for raw images, as CMake finds CMAKE_OBJCOPY: the cross compiler's (`<prefix>-objcopy`
/// next to it), else next to the compiler, else Clang's `llvm-objcopy`, else PATH's.
std::optional<path> find_objcopy(const std_module::Compiler& cxx) {
    const auto dir = cxx.program.parent_path();
    const auto name = cxx.program.stem().string();
    std::vector<std::string> names;
    if (const auto dash = name.rfind('-'); dash != std::string::npos) {
        names.push_back(name.substr(0, dash + 1) + "objcopy");
    }
    names.insert(names.end(), {"objcopy", "llvm-objcopy"});
    for (const auto& n : names) {
        if (fs::is_regular_file(dir / n)) {
            return dir / n;
        }
    }
    for (const auto& n : names) {
        if (auto found = process::find_program(n)) {
            return found;
        }
    }
    return std::nullopt;
}

Result<void> prepare_ninja(const NinjaPlan& plan, const Resolution& resolution, const Profile& profile,
                           const Toolchain& toolchain, const BuildOptions& options, const path& build_dir,
                           const path& output_dir, const firmware::Settings& firmware,
                           const std::map<std::string, path>& host_tools = {}) {
    if (toolchain.min_version && !provision::at_least(plan.cxx.version, *toolchain.min_version)) {
        return fail("the compiler is {} (`{}`), but `toolchain.min-version` asks for {} or newer. Choose another one "
                    "with `toolchain.cxx` (or `toolchain.cc`), or with the CXX/CC environment variables.",
                    plan.cxx.describe(), plan.cxx.program.string(), *toolchain.min_version);
    }
    auto launcher = compiler_launcher();
    if (!launcher) {
        return forward_error(launcher);
    }
    ninja_gen::Settings settings{.profile = profile,
                                 .build_dir = build_dir,
                                 .output_dir = output_dir,
                                 .cxx = plan.cxx,
                                 .cc = plan.cc,
                                 .ar = plan.ar,
                                 .launcher = *launcher,
                                 .sysroot = toolchain.sysroot,
                                 .runner = toolchain.runner,
                                 .static_link = toolchain.static_link,
                                 .color = term::colors_enabled(term::Stream::Err),
                                 .time_trace = options.timings && options.timings->trace,
                                 .prefix_maps = {},
                                 .std_module = std::nullopt,
                                 .std_standard = 0,
#ifdef __APPLE__
                                 .apple = true};
#else
                                 .apple = false};
#endif
    settings.deny_warnings = options.deny_warnings;
    // unsupported() refused whatever target_flags() can't translate.
    if (auto translated = ninja_gen::target_flags(toolchain.cmake_defines);
        std::holds_alternative<ninja_gen::TargetFlags>(translated)) {
        settings.target = std::get<ninja_gen::TargetFlags>(std::move(translated));
    }
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
    // CMake builds for the host's architecture explicitly there; so does this backend.
    if (!toolchain.sysroot) {
        settings.apple_arch = "arm64";
    }
#endif
    if (profile.reproducible) {
        settings.prefix_maps = reproducible::prefix_maps(resolution.root.root, cache_dir_or_none());
    }
    // `import std`: the cached BMIs, for GCC too (cx writes the module mapper here).
    int standard = 0;
    if (!resolution.root.is_workspace_resolution() && resolution.root.import_std) {
        standard = resolution.root.standard;
    }
    for (const auto& pkg : resolution.packages) {
        if (pkg.manifest && pkg.manifest->import_std) {
            standard = std::max(standard, pkg.manifest->standard);
        }
    }
    if (standard > 0) {
        auto flags = std_module_flags(resolution, profile);
        if (toolchain.sysroot) {
            flags.push_back("--sysroot=" + toolchain.sysroot->generic_string());
        }
        auto built =
            std_module::check_supported(plan.cxx)
                .transform_error(
                    [](const Error& e) { return Error{std::format("this build uses `import std`: {}", e.message())}; })
                .and_then([&] { return std_module::find_sources(plan.cxx, flags); })
                .and_then([&](const std::vector<std_module::Module>& modules) {
                    return std_module::ensure({.compiler = plan.cxx, .standard = standard, .flags = flags}, modules);
                });
        if (!built) {
            return forward_error(built);
        }
        settings.std_module = std::move(*built);
        settings.std_standard = standard;
    }
    // `build.module-scan = "p1689"`: the compilers scan, and this program collates (`cx __ninja-dyndep`).
    auto p1689 = p1689_scan(resolution.root);
    if (!p1689) {
        return forward_error(p1689);
    }
    // `[target.<...>.build]`: freestanding code, the linker script and raw images.
    settings.firmware = firmware;
    settings.host_tools = host_tools;
    if (std::ranges::any_of(firmware.binary_formats, [](const std::string& f) { return f != "elf"; })) {
        settings.objcopy = find_objcopy(plan.cxx);
        if (!settings.objcopy) {
            return fail("`binary-formats` needs objcopy, which wasn't found next to the compiler (`{}`) or in PATH",
                        plan.cxx.program.string());
        }
    }
    // This program runs some build steps itself (collating modules; on Windows, copies).
    auto self = process::current_executable();
    if (!self) {
        return forward_error(self);
    }
    settings.cx_program = *self;
#ifdef _WIN32
    settings.windows = true;
#endif
    if (*p1689) {
        settings.p1689 = true;
        if (plan.cxx.kind == std_module::Kind::Gcc) {
            if (!provision::at_least(plan.cxx.version, "14")) {
                return fail("`build.module-scan = \"p1689\"` needs GCC 14 or newer (its `-fdeps-format=p1689r5`), "
                            "but the compiler is {}; use \"text\", or set CXX to a newer compiler",
                            plan.cxx.describe());
            }
        } else if (plan.cxx.kind != std_module::Kind::Msvc) { // cl scans with /scanDependencies
            settings.scan_deps = find_scan_deps(plan.cxx);
            if (!settings.scan_deps) {
                return fail("`build.module-scan = \"p1689\"` needs `clang-scan-deps` for {}, which isn't next to "
                            "`{}` or in PATH; install it (on Debian and Ubuntu: the clang-tools-<version> package), or "
                            "use \"text\"",
                            plan.cxx.describe(), plan.cxx.program.string());
            }
        }
    }
    // `build.artifact-cache`: dependencies' libraries, keyed by cx (ninja_gen::toolchain_identity()).
    if (auto cache = fs::cache_dir(); cache && config::current().artifact_cache()) {
        settings.artifact_cache = *cache / "artifacts";
    }
    auto build_plan = build_model::plan(resolution, plan.layouts, {.unity = profile.unity});
    if (!build_plan) {
        return forward_error(build_plan);
    }
    // Dependencies cx doesn't build (system, vcpkg, Conan, xmake, plain CMake, configure, SCons):
    // configured by CMake as the CMake backend would add them, probed through its file API
    // (cmake_external.hpp).
    settings.cmake_toolchain = plan.cmake_toolchain;
    if (plan.cmake_toolchain) {
        // CMake's CMAKE_CROSSCOMPILING: a target's toolchain file or an explicit system name. A file from
        // CMAKE_TOOLCHAIN_FILE without `--target` is for this machine.
        settings.target.cross = (toolchain.triple && toolchain.toolchain_file) ||
                                toolchain.cmake_defines.contains("CMAKE_SYSTEM_NAME");
    }
    if (!build_plan->external_packages.empty() || !build_plan->gpu_runtimes.empty()) {
        // The GPU runtimes are probed like dependencies; the GPU compilers come with the toolchain.
        auto externals = build_plan->external_packages;
        externals.insert(externals.end(), build_plan->gpu_runtimes.begin(), build_plan->gpu_runtimes.end());
        auto deps_build = configure_shim(resolution, profile, toolchain, options, build_dir, output_dir, firmware);
        auto probed =
            std::move(deps_build).and_then([&](const path& dir) { return cmake_external::read(dir, externals); });
        if (!probed) {
            return forward_error(probed);
        }
        if (!build_plan->gpu_runtimes.empty()) {
            auto probed_toolchain = cmake_external::read_toolchain(build_dir / "cmake-deps" / "build");
            if (!probed_toolchain) {
                return forward_error(probed_toolchain);
            }
            settings.gpu = std::move(probed_toolchain->gpu);
        }
        const auto deps_build_dir = build_dir / "cmake-deps" / "build";
        settings.external_packages = std::move(*probed);
        // Their sources in compile_commands.json too, as with the CMake backend (the probes aside).
        if (auto commands = fs::read_file(deps_build_dir / "compile_commands.json").and_then(json::parse);
            commands && commands->as_array() != nullptr) {
            for (const auto& entry : *commands->as_array()) {
                const auto* file = entry.find("file");
                if (file != nullptr && file->as_string() != nullptr &&
                    !path{*file->as_string()}.filename().string().starts_with("cx_probe.")) {
                    settings.cmake_commands.push_back(entry);
                }
            }
        }
        settings.cmake_build_dir = deps_build_dir;
        // Only the probes of dependencies CMake builds; found packages and the GPU runtimes are
        // prebuilt, so a warm build that has only those gets no step that runs every time.
        std::map<std::string, cmake_external::Usage> built;
        for (const auto& package : build_plan->external_packages) {
            if (const auto it = settings.external_packages.find(package); it != settings.external_packages.end()) {
                built.emplace(package, it->second);
            }
        }
        auto step = cmake_external::build_step(deps_build_dir, built);
        if (!step) {
            return forward_error(step);
        }
        if (!step->targets.empty()) {
            settings.cmake_build =
                step->ninja ? std::vector<std::string>{step->ninja->string(), "-C", deps_build_dir.string()}
                            : std::vector<std::string>{cmake_program(), "--build", deps_build_dir.string(), "--target"};
            settings.cmake_build.insert(settings.cmake_build.end(), step->targets.begin(), step->targets.end());
        }
    }
    const auto write = [&]() -> Result<void> {
        return ninja_gen::generate(*build_plan, settings).and_then([&](const ninja_gen::Output& out) {
            Result<void> written = fs::create_directories(build_dir);
            for (const auto& [file, text] : std::vector<std::pair<path, std::string_view>>{
                     {build_dir / "build.ninja", out.build_ninja},
                     {build_dir / "compile_commands.json", out.compile_commands},
                     {build_dir / "CTestTestfile.cmake", out.ctest_file},
                     {build_dir / ninja_gen::kInstallList, out.install_list}}) {
                written = std::move(written).and_then(
                    [&] { return fs::write_if_changed(file, std::string{text}).transform([](bool) {}); });
            }
            for (const auto& [file, text] : out.files) {
                written = std::move(written).and_then(
                    [&] { return fs::write_if_changed(file, text).transform([](bool) {}); });
            }
            return written;
        });
    };
    // The remote artifact store fills the cache with what this build lists, then the build is
    // written again to use it (as the CMake backend configures again).
    return write().and_then([&]() -> Result<void> {
        auto store = artifact_store::settings();
        if (!store) {
            return forward_error(store);
        }
        if (!*store || !settings.artifact_cache ||
            artifact_store::fetch(**store, artifact_store::listed(build_dir)) == 0) {
            return {};
        }
        return write();
    });
}

} // namespace

/// Cross builds with build-dependencies under the Ninja backend: their programs are built for the
/// host in `target/host/<profile>/cx-ninja/` (a host plan and build.ninja), and the target build's
/// generators run those. Returns `<package>/<binary>` to program; nothing without `--target`.
Result<std::map<std::string, path>> build_host_tools_ninja(const Resolution& resolution, const Manifest& manifest,
                                                           const Profile& profile, const Toolchain& toolchain,
                                                           const BuildOptions& options, unsigned jobs) {
    std::map<std::string, path> out;
    const auto tools = build_tools(resolution);
    if (!toolchain.triple || tools.empty()) {
        return out;
    }
    auto host = resolve_toolchain(manifest, config::current(), std::nullopt);
    if (!host) {
        return forward_error(host);
    }
    auto planned = plan_ninja(resolution, profile, *host, options, {});
    if (!planned) {
        return forward_error(planned);
    }
    if (!planned->first) {
        return fail("the build-dependencies can't be built for the host with the Ninja backend: {}; set "
                    "`build.backend = \"cmake\"`",
                    planned->second);
    }
    const auto output_dir = manifest.target_dir() / "host" / profile.name;
    const auto build_dir = output_dir / ninja_gen::kBuildDir;
    std::vector<std::string> targets;
    for (const auto& name : tools) {
        const auto layout = planned->first->layouts.find(name);
        if (layout == planned->first->layouts.end()) {
            return fail("build-dependency `{}` must be a cx package with binaries", name);
        }
        for (const auto* t : layout->second.of(Target::Kind::Bin)) {
            targets.push_back(executable_target(name, *t));
#ifdef _WIN32
            const std::string_view exe = ".exe";
#else
            const std::string_view exe;
#endif
            out.emplace(name + "/" + t->name, build_dir / kToolsDir / name / (t->name + std::string{exe}));
        }
    }
    term::status("Compiling", "build-dependencies for the host ({})", output_dir.string());
    PackageRoots roots;
    for (const auto& pkg : resolution.packages) {
        if (!pkg.is_external()) {
            roots.emplace_back(pkg.source_dir, pkg.name);
        }
    }
    return prepare_ninja(*planned->first, resolution, profile, *host, options, build_dir, output_dir, {})
        .and_then([&] {
            return compile(build_dir, jobs, profile, false, targets, roots, std::nullopt, {}, planned->first->ninja);
        })
        .transform([&] { return std::move(out); });
}

/// Cross builds with build-dependencies: builds their binaries for the host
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
        .and_then([&](bool) {
            return foreign::prepare(resolution, *host, manifest.target_dir(), true, profile.name,
                                    profile.cmake_build_type());
        })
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

std::vector<std::string> generator_targets(const Resolution& resolution, const std::vector<std::string>& packages,
                                           bool host_tools) {
    std::set<std::string> seen;
    std::set<std::string> targets;
    std::vector<std::string> pending = packages;
    const auto follow = [&](const std::vector<std::string>& names) {
        pending.insert(pending.end(), names.begin(), names.end());
    };
    while (!pending.empty()) {
        const auto name = std::move(pending.back());
        pending.pop_back();
        if (!seen.insert(name).second) {
            continue;
        }
        const auto* pkg = resolution.find(name);
        const bool root = pkg == nullptr && name == resolution.root.name;
        if (root) {
            follow(resolution.root_dependencies);
            follow(resolution.root_dev_dependencies);
        } else if (pkg != nullptr) {
            follow(pkg->dependencies);
        }
        if (!host_tools && (root || pkg != nullptr)) {
            follow(root ? resolution.root_build_dependencies : pkg->build_dependencies);
        }
        if (root ? !resolution.root.generators.empty()
                 : pkg != nullptr && pkg->manifest && !pkg->manifest->generators.empty()) {
            targets.insert(generator_target(name));
        }
    }
    return {targets.begin(), targets.end()};
}

Result<path> generate(const Resolution &resolution) {
    const auto dir = resolution.root.target_dir() / "cx";
    return generate_cmake(resolution)
        .and_then([&](const std::string &text) { return fs::write_if_changed(dir / "CMakeLists.txt", text); })
        .transform([&](bool) { return dir; });
}

path test_program_path(const path& build_dir, const Profile& profile, std::string_view package, const Target& test,
                       bool qualify) {
    const auto file = executable_target(package, test, qualify) + std::string{executable_suffix()};
    const auto in_configuration = build_dir / std::string{profile.cmake_build_type()} / file;
    return !fs::exists(build_dir / file) && fs::exists(in_configuration) ? in_configuration : build_dir / file;
}

std::set<path> checked_sources(const BuiltPackage& package, bool all_targets) {
    std::set<path> files;
    for (const auto& f : package.layout.library_sources) {
        files.insert(f.lexically_normal());
    }
    for (const auto& t : package.layout.targets) {
        if (t.kind == Target::Kind::Bin || all_targets) {
            for (const auto& f : t.sources) {
                files.insert(f.lexically_normal());
            }
        }
    }
    return files;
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

Result<void> apply_profile_standard(Resolution &resolution, const Profile &profile) {
    if (!profile.standard) {
        return {};
    }
    if (!resolution.root.is_workspace_resolution()) {
        if (auto applied = apply_profile_standard(resolution.root, profile); !applied) {
            return applied;
        }
    }
    for (auto &pkg : resolution.packages) {
        if (pkg.manifest && std::ranges::contains(resolution.root.workspace_members, pkg.name)) {
            if (auto applied = apply_profile_standard(*pkg.manifest, profile); !applied) {
                return applied;
            }
        }
    }
    return {};
}

Result<std::map<std::string, cmake_external::Usage>>
dependency_usage(const Resolution& resolution, const Toolchain& toolchain, const path& work_dir) {
    std::vector<std::string> packages;
    for (const auto& pkg : resolution.packages) {
        if (pkg.kind != ResolvedPackage::Kind::Native) { // the ones the project has probes for
            packages.push_back(pkg.name);
        }
    }
    if (packages.empty()) {
        return std::map<std::string, cmake_external::Usage>{};
    }
    return resolve_profile(resolution.root, "debug").and_then([&](const Profile& profile) {
        return configure_shim(resolution, profile, toolchain, {}, work_dir, work_dir, {})
            .and_then([&](const path& dir) { return cmake_external::read(dir, packages); });
    });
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
    Toolchain toolchain = std::move(*resolved_toolchain);
    const auto output_dir = options.output_dir.value_or(toolchain.output_dir(manifest.target_dir(), profile.name));
    auto build_dir = output_dir / "build";
    const unsigned jobs = options.jobs.value_or(std::max(1U, std::thread::hardware_concurrency()));
    const bool workspace = manifest.is_workspace_resolution();
    // `--timings`: nothing is measured without it.
    std::optional<timings::Collector> collector;
    if (options.timings) {
        collector.emplace(start);
    }
    const auto collected = [&]() -> MaybeCollector {
        return collector ? MaybeCollector{*collector} : std::nullopt;
    };
    using Clock = timings::Collector::Clock;
    const auto timed = [&](std::string name, Clock::time_point from) {
        if (collector) {
            collector->phase(std::move(name), from, Clock::now());
        }
    };
    auto phase_start = Clock::now();

    // The CMake backend needs CMake; the Ninja backend only ctest, for `cx test`.
    std::optional<NinjaPlan> ninja_plan;
    // `[target.<...>.build]`: freestanding code, a linker script, images.
    firmware::Settings firmware_settings;
    // From the first write below target/ to the end of the build; downloads don't need it.
    std::optional<BuildLock> lock;
    return (workspace ? Result<void>{} : check_buildable(manifest))
        .and_then([&] {
            auto resolving = options.resolve;
            resolving.check_freestanding = true;
            return resolve(manifest, resolving);
        })
        .transform([&](Resolution resolution) {
            timed("resolve and fetch", phase_start);
            if (messages::json_mode()) {
                messages::emit(messages::resolved(resolution));
            }
            return resolution;
        })
        .and_then([&](Resolution resolution) -> Result<BuildResult> {
            // A profile's `standard` replaces the members' before anything reads it.
            if (auto applied = apply_profile_standard(resolution, profile); !applied) {
                return forward_error(applied);
            }
            auto locked = BuildLock::acquire(manifest.target_dir());
            if (!locked) {
                return forward_error(locked);
            }
            lock.emplace(std::move(*locked));
            // Build scripts first: what they report joins the packages' settings for both backends.
            note_build_scripts(resolution);
            phase_start = Clock::now();
            auto scripts = build_script::run(
                resolution, {.profile = profile.name, .output_dir = output_dir, .toolchain = toolchain});
            if (!scripts) {
                return forward_error(scripts);
            }
            if (*scripts > 0) {
                timed("build scripts", phase_start);
            }
            // The packages whose targets this build is about.
            std::vector<BuiltPackage> packages;
            if (!workspace) {
                const auto& root = resolution.root;
                auto layout = scan_layout(root);
                if (!layout) {
                    return forward_error(layout);
                }
                add_generated_sources(*layout, root, generated_dir(root.target_dir(), root.name));
                packages.push_back({root, std::move(*layout), resolution.root_features});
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
            const auto platform = options.platform ? cfg::from_triple(*options.platform) : cfg::host();
            auto firmware = firmware::settings_for(manifest, platform, resolution);
            if (!firmware) {
                return forward_error(firmware);
            }
            firmware_settings = std::move(*firmware);
            if (firmware_settings.freestanding) {
                if (auto hosted = firmware::check_freestanding(resolution); !hosted) {
                    return forward_error(hosted);
                }
            }
            auto backend = choose_backend(manifest, resolution, profile, toolchain, options, firmware_settings);
            if (!backend) {
                return forward_error(backend);
            }
            ninja_plan = std::move(*backend);
            if (ninja_plan) {
                build_dir = output_dir / ninja_gen::kBuildDir;
            }
            const auto announce = [&] {
                if (packages.size() == 1) {
                    const auto& m = packages.front().manifest;
                    term::status(options.check_only ? "Preparing" : "Compiling", "{} v{} ({})", m.name, m.version,
                                 m.root.string());
                } else {
                    term::status(options.check_only ? "Preparing" : "Compiling", "workspace with {} members ({})",
                                 packages.size(), manifest.root.string());
                }
            };
            phase_start = Clock::now();
            auto prepared =
                ninja_plan
                    ? Result<void>{}.and_then([&] {
                          announce();
                          auto host_tools =
                              build_host_tools_ninja(resolution, manifest, profile, toolchain, options, jobs);
                          if (!host_tools) {
                              return Result<void>{std::unexpected(host_tools.error())};
                          }
                          return prepare_ninja(*ninja_plan, resolution, profile, toolchain, options, build_dir,
                                               output_dir, firmware_settings, *host_tools)
                              .transform([&] {
                                  timed("generate and prepare", phase_start);
                                  compile_commands::update(manifest.root, manifest.target_dir(), build_dir);
                              });
                      })
                    : require_cmake()
                          .and_then([&] { return generate(resolution); })
                          .and_then([&](const path& source_dir) {
                              announce();
                              auto host_args = build_host_tools(resolution, manifest, profile, toolchain, jobs);
                              if (!host_args) {
                                  return Result<void>{std::unexpected(host_args.error())};
                              }
                              // vcpkg ports, make and SCons for dependencies with other build systems.
                              auto foreign_args =
                                  foreign::prepare(resolution, toolchain, manifest.target_dir(), false, profile.name,
                                                   profile.cmake_build_type(), options.resolve.locked);
                              if (!foreign_args) {
                                  return Result<void>{std::unexpected(foreign_args.error())};
                              }
                              host_args->insert(host_args->end(), foreign_args->begin(), foreign_args->end());
                              // `import std`: the standard library module (cached BMIs, or its sources for CMake).
                              auto std_args = prepare_std_module(resolution, toolchain, profile);
                              if (!std_args) {
                                  return Result<void>{std::unexpected(std_args.error())};
                              }
                              host_args->insert(host_args->end(), std_args->begin(), std_args->end());
                              const auto firmware_args = firmware::cmake_args(firmware_settings);
                              host_args->insert(host_args->end(), firmware_args.begin(), firmware_args.end());
                              // `--timings=trace` compiles the root package with -ftime-trace (cmake_gen.cpp).
                              host_args->push_back(std::format(
                                  "-DCX_TIME_TRACE={}", options.timings && options.timings->trace ? "ON" : "OFF"));
                              // The paths a reproducible build maps (cmake_gen.cpp applies them).
                              host_args->push_back(
                                  std::format("-DCX_REPRODUCIBLE={}", profile.reproducible ? "ON" : "OFF"));
                              // `--deny-warnings`: a cache variable, so toggling it only reconfigures.
                              host_args->push_back(
                                  std::format("-DCX_DENY_WARNINGS={}", options.deny_warnings ? "ON" : "OFF"));
                              host_args->push_back(std::format(
                                  "-DCX_PREFIX_MAPS={}", profile.reproducible ? cmake_list(reproducible::prefix_maps(
                                                                                    manifest.root, cache_dir_or_none()))
                                                                              : std::string{}));
                              // The compiler of CUDA sources: switching between nvcc and Clang needs a
                              // fresh CMake cache, like another C++ compiler (see configure()).
                              host_args->push_back(std::format(
                                  "-DCX_CUDA_COMPILER={}", resolution.root.build.cuda
                                                               ? resolution.root.build.cuda->compiler.value_or("nvcc")
                                                               : std::string{}));
                              timed("generate and prepare", phase_start);
                              phase_start = Clock::now();
                              return configure(source_dir, build_dir, output_dir, profile, toolchain,
                                               options.install_lib.value_or(""), *host_args)
                                  .and_then([&]() -> Result<void> {
                                      timed("configure", phase_start);
                                      phase_start = Clock::now();
                                      // Compiled dependencies from the remote artifact store. CMake
                                      // decided what to import while configuring, so configure again if any came.
                                      auto store = artifact_store::settings();
                                      if (!store) {
                                          return forward_error(store);
                                      }
                                      if (!*store ||
                                          artifact_store::fetch(**store, artifact_store::listed(build_dir)) == 0) {
                                          return {};
                                      }
                                      (void)fs::remove_file(build_dir / "cx-configure.stamp");
                                      auto again = configure(source_dir, build_dir, output_dir, profile, toolchain,
                                                             options.install_lib.value_or(""), *host_args);
                                      timed("artifact store fetch", phase_start);
                                      return again;
                                  })
                                  .transform([&] {
                                      // Before compiling, so editors have the flags even when
                                      // the build then fails on a compile error.
                                      compile_commands::update(manifest.root, manifest.target_dir(), build_dir);
                                  });
                          });
            return std::move(prepared)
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
                    phase_start = Clock::now();
                    // A fixed date for __DATE__/__TIME__ and the tools that read it.
                    std::vector<std::pair<std::string, std::string>> env;
                    if (profile.reproducible) {
                        auto epoch =
                            options.source_date_epoch
                                ? Result<std::string>{*options.source_date_epoch}
                                : reproducible::source_date_epoch(environment("SOURCE_DATE_EPOCH"),
                                                                  reproducible::last_commit_time(manifest.root));
                        if (!epoch) {
                            return Result<void>{std::unexpected(epoch.error())};
                        }
                        env.emplace_back("SOURCE_DATE_EPOCH", *epoch);
                        env.emplace_back("ZERO_AR_DATE", "1"); // Apple's ar and ld64
                    }
                    const auto ninja = ninja_plan ? std::optional<path>{ninja_plan->ninja} : std::nullopt;
                    if (options.check_only && !ninja_plan) {
                        // CMake's module maps, which the checked sources' commands read.
                        std::set<path> files;
                        if (options.check_files) {
                            files.insert(options.check_files->begin(), options.check_files->end());
                        } else {
                            for (const auto& p : packages) {
                                files.merge(checked_sources(p, options.check_all_targets));
                            }
                        }
                        const auto maps = module_map_targets(build_dir, files);
                        targets.insert(targets.end(), maps.begin(), maps.end());
                    }
                    Result<void> compiled;
                    if (generators_first() && !options.check_only) {
                        std::vector<std::string> names;
                        for (const auto& p : packages) {
                            names.push_back(p.manifest.name);
                        }
                        const auto generators = generator_targets(resolution, names, toolchain.triple.has_value());
                        if (!generators.empty()) {
                            compiled = compile(build_dir, jobs, profile, false, generators, roots, collected(), env, ninja);
                        }
                    }
                    compiled = std::move(compiled).and_then([&] {
                        return compile(build_dir, jobs, profile, !options.package && !options.check_only, targets, roots,
                                       collected(), env, ninja);
                    });
                    timed("compile", phase_start);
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
                        phase_start = Clock::now();
                        return artifact_store::store(**store, artifact_store::listed(build_dir))
                            .transform([&](std::size_t) {
                timed("artifact store upload", phase_start); });
                    }
                    return {};
                })
                .and_then([&]() -> Result<void> {
                if (!collector) {
                    return {};
                }
                return report_timings(*collector, *options.timings, resolution, packages, manifest, profile, jobs,
                                      build_dir);
                })
                .and_then([&]() -> Result<void> {
                    // The hashes of what a reproducible build made, for attestations.
                    if (!profile.reproducible || options.check_only) {
                        return {};
                    }
                    return reproducible::hash_outputs(output_dir, built_outputs(packages, output_dir, options))
                        .and_then([&](const reproducible::Outputs& outputs) {
                return fs::write_if_changed(output_dir / reproducible::kOutputsFile,
                                            reproducible::format_outputs(outputs));
                        })
                        .transform([](bool) {});
                })
                .transform([&] {
                    // Firmware: how much flash and RAM the programs take.
                    if (firmware_settings.any() ||
                        (options.platform && cfg::from_triple(*options.platform).os == "none")) {
                        report_sizes(packages, output_dir);
                    }
                    for (const auto &p : packages) {
                        note_skipped(p.layout, p.features, options);
                        if (messages::json_mode()) {
                            emit_artifacts(p, output_dir, build_dir, profile, resolution.root.workspace_members.size() > 1,
                                           options);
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
                    auto outputs = built_outputs(packages, output_dir, options);
                    return BuildResult{
                        .resolution = std::move(resolution),
                        .profile = profile,
                        .toolchain = toolchain,
                        .build_dir = build_dir,
                        .output_dir = output_dir,
                        .packages = std::move(packages),
                        .outputs = std::move(outputs),
                    };
                });
        });
}

} // namespace cx
