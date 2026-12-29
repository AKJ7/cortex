/**
 * @file manifest.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The parsed `cx.toml`: packages, dependencies, settings, and their validation.
 */
#pragma once

#include "cx/formats/toml.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/resolve/version_set.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx {

inline constexpr std::string_view kManifestName = "cx.toml";
inline constexpr std::string_view kLockfileName = "cx.lock";

enum class Language { C, Cxx };

std::string_view to_string(Language language);

/// Where a dependency comes from.
struct GitSource {
    std::string url;
    // At most one of these is set; none means the remote's default branch (HEAD).
    std::optional<std::string> tag;
    std::optional<std::string> branch;
    std::optional<std::string> rev;

    /// The ref to resolve in the repository (tag, branch, rev or HEAD).
    [[nodiscard]] std::string ref() const;
    /// Stable identifier used in the lockfile: "git+<url>?tag=<tag>".
    [[nodiscard]] std::string source_id() const;
};

struct PathSource {
    std::filesystem::path path; // absolute, resolved relative to the manifest
};

/// A versioned package from a registry index.
struct RegistrySource {
    std::string requirement;             // as written, e.g. "^1.2"
    VersionSet versions;                 // parsed requirement
    std::optional<std::string> registry; // registry name; nullopt = the default registry
};

/// A package found on the system through CMake's find_package().
struct SystemSource {
    std::string package;                  // find_package name, defaults to the dependency name
    std::optional<std::string> version;   // minimum version passed to find_package
    std::vector<std::string> components;  // find_package COMPONENTS
    /** `pkg-config = "<module>"`: found with pkg-config instead of find_package(); `version` is then a
     * cx requirement. */
    std::optional<std::string> pkg_config = std::nullopt;
};

/// A port installed by vcpkg (`{ vcpkg = true }`), then found with find_package()
/// like a system package (its `package`, `version` and `components` are in `system`).
struct VcpkgSource {
    std::string port; // the vcpkg port, defaults to the dependency name
};

/** @brief A Conan reference: `name/version[@user/channel]`, the version maybe a range. */
struct ConanReference {
    std::string name;
    /** The version or a range such as `[>=1.83 <1.87]`; `[*]` for any. */
    std::string version;
    std::optional<std::string> user = std::nullopt;
    std::optional<std::string> channel = std::nullopt;

    /** @brief The reference as Conan writes it. */
    [[nodiscard]] std::string to_string() const;
};

/**
 * @brief Parses a Conan reference: `name/version`, `name/[range]` or `name/version@user/channel`.
 *
 * @param text The reference as written
 * @return The reference, or an error saying what's wrong with it
 */
Result<ConanReference> parse_conan_reference(std::string_view text);

/** @brief A package installed by Conan (`{ conan = "openssl/3.3.2" }`), found with find_package(). */
struct ConanSource {
    ConanReference reference;
    /** `remote`: one of the user's Conan remotes; nullopt: Conan's order. */
    std::optional<std::string> remote = std::nullopt;
};

/** @brief An xrepo package spec: `"name version"`, or the name alone for any version. */
struct XrepoSpec {
    std::string name;
    /** The version or a range such as `5.x`; nullopt: the newest. */
    std::optional<std::string> version = std::nullopt;

    /** @brief The spec as xrepo takes it: `name version` or `name`. */
    [[nodiscard]] std::string to_string() const;
};

/**
 * @brief Parses an xrepo package spec: `"name"` or `"name version"`.
 *
 * @param text The spec as written
 * @return The spec, or an error for an empty one or one with more than two words
 */
Result<XrepoSpec> parse_xrepo_spec(std::string_view text);

/// How a git or path dependency without a cx.toml is built (`build-system`).
/// `Auto` looks for CMakeLists.txt, then configure (or configure.ac), then SConstruct.
enum class BuildSystem { Auto, CMake, Configure, SCons };

std::string_view to_string(BuildSystem build_system);

struct Dependency {
    std::string name;
    enum class Kind { Registry, Git, Path, System, Vcpkg, Conan, Xmake } kind = Kind::Path;
    RegistrySource registry;
    GitSource git;
    PathSource path;
    SystemSource system; // System, and the find_package() part of Vcpkg and Conan
    VcpkgSource vcpkg;
    /** `conan = "<reference>"`. */
    ConanSource conan = {};
    /** `xmake = "<spec>"`, linked as an imported `<name>::<name>` made from `xrepo fetch`. */
    XrepoSpec xmake = {};
    BuildSystem build_system = BuildSystem::Auto; // git/path sources without a cx.toml
    /// Libraries a `configure` or SCons project builds, as `[<dir>/]<name>`: with
    /// configure relative to its install prefix's `lib/`, with SCons to its source
    /// tree. Empty means the dependency name without a `lib` prefix.
    std::vector<std::string> libs;
    /// Include directories of a configure (relative to the install prefix, default
    /// `include`) or SCons project (relative to its source tree, default `include`,
    /// else the top directory).
    std::vector<std::string> include_dirs;
    /// For git/path dependencies on plain CMake projects (no cx.toml): the version
    /// the source provides, so registry requirements on it can be checked. A cx
    /// package's version always comes from its own cx.toml.
    std::optional<Version> provided_version;
    /// Only included when one of the package's features enables it.
    bool optional = false;
    /// Features of the dependency to enable, and whether to enable its `default` feature.
    std::vector<std::string> features;
    bool default_features = true;
    /// CMake targets to link. Empty means "guess": <name>::<name>, then <name>.
    std::vector<std::string> targets;
    /// Extra -D options passed when configuring a plain CMake dependency.
    std::vector<std::string> options;
    /// Declared as `{ workspace = true }`: the source came from [workspace.dependencies].
    bool inherited = false;
    /// `public = true`: part of the library's interface, so its users get its headers too
    ///. nullopt: not stated; public only if the package's own public headers
    /// include it.
    std::optional<bool> is_public;
    /// Declared in `[target.<platform>.dependencies]`: only used when building for a
    /// platform that `<platform>` (a `cfg(...)` or a triple) applies to.
    std::optional<std::string> platform;
    /** `license`: the SPDX expression of a source without a cx.toml, for `cx sbom`. */
    std::optional<std::string> license;
    /** `links`: the native library the package provides (`z` for zlib), when it doesn't say so itself. */
    std::optional<std::string> links = std::nullopt;

    /// System, vcpkg, Conan and xmake packages are found outside cx's solver: they never
    /// enter it or cx.lock.
    [[nodiscard]] bool is_external() const {
        return kind == Kind::System || kind == Kind::Vcpkg || kind == Kind::Conan || kind == Kind::Xmake;
    }
};

/**
 * @brief How an external dependency (system, vcpkg, Conan, xmake) is identified, for messages and
 *        conflicts: `system+ZLIB`, `vcpkg+zlib`, `conan+openssl/3.3.2`, `xmake+glfw 3.4`.
 *
 * @param dep The declaration
 * @return The id ("" for the other kinds)
 */
std::string external_source_id(const Dependency& dep);

/**
 * @brief The exact version a Conan or xmake declaration asks for, as a semver version.
 *
 * `1.3.1` is itself; `3.4` and `2` are padded with zeros (`3.4.0`, `2.0.0`). Ranges (`[>=1.83 <1.87]`,
 * `5.x`), versions without one, versions semver can't express (`1.2.3.4`, `cci.20230101`) and other
 * kinds of dependency have none. A root declaration with one overrides other packages' declarations
 * of the same name.
 *
 * @param dep The declaration
 * @return The version, or nullopt when there is no exact one
 */
std::optional<Version> exact_external_version(const Dependency& dep);

/**
 * @brief `[lints]` (or `[workspace.lints]`): the warnings the members' own code is compiled with.
 *
 * Dependencies never get them. A package without `[lints]` has the `default` level, or `none`
 * with `build.warnings = false`.
 */
struct LintsSpec {
    /** `level`: a set of warnings, from none to every portable lint. */
    enum class Level { None, Default, Strict, Pedantic };
    /** What one portable lint is set to. */
    enum class Setting { Allow, Warn, Deny };
    Level level = Level::Default;
    /** `deny-warnings`: every warning is an error (`COMPILE_WARNING_AS_ERROR`). */
    bool deny_warnings = false;
    /** The portable lints set explicitly, by name (`conversion = "deny"`). */
    std::map<std::string, Setting> lints = {};
    /** `[lints.gcc] flags`, `[lints.clang] flags` and `[lints.msvc] flags`: passed as written. */
    std::vector<std::string> gcc_flags = {};
    std::vector<std::string> clang_flags = {};
    std::vector<std::string> msvc_flags = {};

    bool operator==(const LintsSpec&) const = default;
};

/// `[workspace]` in a workspace's root cx.toml.
struct WorkspaceSpec {
    std::vector<std::string> members; // directories or globs, relative to the root
    std::vector<std::string> exclude;
    /// [workspace.dependencies]: what `{ workspace = true }` in a member refers to.
    std::vector<Dependency> dependencies;
    /** `[workspace.metadata]`: tables for other tools, never interpreted by cx. */
    std::optional<toml::Table> metadata = std::nullopt;
    /** `[workspace.lints]`: what `[lints] workspace = true` in a member refers to. */
    std::optional<LintsSpec> lints = std::nullopt;
};

/**
 * @brief `[package.metadata.cx]`: cx's own opt-outs from optional checks.
 */
struct MetadataCx {
    /** Dependencies `cx check --unused-deps` treats as used, though no header of theirs is included. */
    std::vector<std::string> used_dependencies = {};
    /** Feature sets `--each-feature`/`--feature-powerset` skip, each sorted. */
    std::vector<std::vector<std::string>> skip_feature_sets = {};
    /** Public headers `cx semver-check` leaves out: globs relative to the package's root. */
    std::vector<std::string> semver_check_exclude = {};
};

/**
 * @brief `[build.cuda]` or `[build.hip]`: how a package's GPU sources (`.cu`, `.hip`) are compiled.
 *
 * `architectures` and `compiler` only count in the root's (workspace root's) cx.toml: every
 * package's GPU code is compiled for the same devices with the same compiler.
 */
struct GpuSettings {
    /** `architectures`: `CMAKE_<LANG>_ARCHITECTURES`; empty: the compiler's default. */
    std::vector<std::string> architectures = {};
    /** `standard`: the C++ standard of the GPU sources; nullopt: `package.standard` (CUDA: at most 20). */
    std::optional<int> standard = std::nullopt;
    /** `separable-compilation` (CUDA): relocatable device code, so kernels may call device code of other files. */
    bool separable_compilation = false;
    /** `compiler` (CUDA): "nvcc" (nullopt: the default) or "clang", the C++ compiler compiling CUDA itself. */
    std::optional<std::string> compiler = std::nullopt;
    /** `required-features`: the GPU sources are only built, and the toolkit only needed, with these features. */
    std::vector<std::string> required_features = {};
};

/**
 * @brief `[build.sycl]`: the package's C++ is SYCL code, compiled and linked with `-fsycl`.
 *
 * `targets` only counts in the root's (workspace root's) cx.toml.
 */
struct SyclSettings {
    /** `targets`: `-fsycl-targets` (e.g. "spir64", "nvptx64-nvidia-cuda"); empty: the compiler's default. */
    std::vector<std::string> targets = {};
    /** `required-features`: `-fsycl` only with these features, so the package builds with any compiler without them. */
    std::vector<std::string> required_features = {};
};

struct BuildSettings {
    std::vector<std::string> defines;       // target_compile_definitions
    std::vector<std::string> flags;         // target_compile_options
    /** `c-flags` and `cxx-flags`: compile options of the C or the C++ sources only, after `flags`. */
    std::vector<std::string> c_flags = {};
    std::vector<std::string> cxx_flags = {};
    std::vector<std::string> link_flags;    // target_link_options
    std::vector<std::string> link_libraries; // extra libraries (e.g. "m", "pthread")
    std::vector<std::string> include_dirs;  // extra include directories (relative to package root)
    bool warnings = true;                   // enable a sensible warning set
    /** Headers to precompile: `<vector>` as written, or paths relative to the package. */
    std::vector<std::string> precompiled_headers = {};
    /** Unity builds by default (`[build] unity`); a profile's `unity` wins. */
    bool unity = false;
    /** `build.backend`: "cmake", "ninja" or "auto" (nullopt: the configuration's, else "cmake"). */
    std::optional<std::string> backend = std::nullopt;
    /** `build.module-scan`: "text" or "p1689" (nullopt: the configuration's, else "text"). */
    std::optional<std::string> module_scan = std::nullopt;
    /** `[build.cuda]`: settings of the `.cu` sources. */
    std::optional<GpuSettings> cuda = std::nullopt;
    /** `[build.hip]`: settings of the `.hip` sources. */
    std::optional<GpuSettings> hip = std::nullopt;
    /** `[build.sycl]`: the package is SYCL code. */
    std::optional<SyclSettings> sycl = std::nullopt;
};

/// A `[[bin]]`, `[[example]]`, `[[bench]]` or `[[fuzz]]` entry: a target the layout conventions
/// can't express, or extra settings for one they found.
struct TargetSpec {
    std::string name;
    std::optional<std::string> path; // relative to the package root
    std::vector<std::string> required_features;
    /** `[[bench]] harness` or `[test.programs.<name>] framework`; nullopt: the default. */
    std::optional<std::string> harness = std::nullopt;
};

/**
 * @brief What a package's build script (`build.c`, `build.cpp`) added to its build when it last ran.
 *
 * Not read from cx.toml: `build_script::run` fills it in and appends the same values to the
 * package's `[build]` settings, so both backends build them like `[build]`'s; `cx why` uses this
 * record to name the script as their origin.
 */
struct ScriptSettings {
    /** The script, e.g. `<package>/build.cpp`; empty when it hasn't run. */
    std::filesystem::path script = {};
    /** The result file it wrote. */
    std::filesystem::path result = {};
    /** Library sources it added (absolute). */
    std::vector<std::filesystem::path> sources = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    /** Absolute include directories. */
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> link_libraries = {};
    std::vector<std::string> link_flags = {};
};

/// `[lib] kind`: what the root package's library is built as.
enum class LibraryKind { Static, Shared, Both };

std::string_view to_string(LibraryKind kind);

/// One `[[generate]]` entry: a command that writes files at build time.
struct GeneratorSpec {
    std::vector<std::string> command; // `{out}`, `{root}` and `{bin:<package>/<binary>}` are replaced
    std::vector<std::string> inputs;  // globs relative to the package root; changes re-run it
    std::vector<std::string> outputs; // relative to `{out}`; .c/.cc/.cpp become library sources
};

/**
 * @brief One `[[resource]]` entry: files a package's programs read at run time.
 *
 * `cx build` copies them next to the programs, `cx install` into `<prefix>/share/<package>/`.
 */
struct ResourceSpec {
    /** Globs relative to the package root. */
    std::vector<std::string> files;
    /** The directory they go to, relative to the program's directory ("." for next to it). */
    std::string to = ".";
    /** The programs that get them, as `<kind>:<name>` (`bin:editor`); empty: every program of the package. */
    std::vector<std::string> targets = {};
};

/// `[toolchain]`: which compilers to use. Also in the config files.
struct ToolchainSpec {
    std::optional<std::string> cc;
    std::optional<std::string> cxx;
    std::optional<std::string> min_version; // of the C++ (else C) compiler
    /** `compiler`: "system", "msvc" or a managed "clang@22"; never set with `cc`/`cxx`. */
    std::optional<std::string> compiler;
    /** Where `compiler` was set, for messages: "cx.toml", or a configuration file's origin. */
    std::string compiler_origin;
};

/// `[target.<triple>]`: how to build for another platform with `--target <triple>`.
struct PlatformSpec {
    std::optional<std::filesystem::path> toolchain_file; // CMAKE_TOOLCHAIN_FILE, absolute
    std::optional<std::filesystem::path> sysroot;        // CMAKE_SYSROOT
    std::optional<std::vector<std::string>> runner;      // runs target programs, e.g. qemu
    std::optional<std::string> cc;
    std::optional<std::string> cxx;
    /** `cmake-defines`: `-D<KEY>=<VALUE>` for configuring, e.g. `ANDROID_ABI`. */
    std::optional<std::map<std::string, std::string>> cmake_defines = std::nullopt;
    /** `static`: link executables statically (default: on for musl targets). */
    std::optional<bool> static_link = std::nullopt;
};

/// `[resolver]` in the root manifest.
/**
 * @brief `[target.<cfg-or-triple>.build]`: firmware settings for the targets the key applies to.
 */
struct TargetBuildSpec {
    /** The key as written: `cfg(target_os = "none")` or a triple. */
    std::string key;
    std::optional<bool> freestanding = std::nullopt;
    /** As written: relative to the package root, or `{pkg:<name>}/<path>`. */
    std::optional<std::string> linker_script = std::nullopt;
    std::optional<std::vector<std::string>> binary_formats = std::nullopt;
};

/** @brief A requirement in `[resolver.constraints]` or `[resolver.overrides]`. */
struct ResolverRequirement {
    /** As written, e.g. ">=1.3.1". */
    std::string requirement;
    VersionSet versions;
};

/** @brief A time or duration from `[resolver]` or the command line: its value, and its text for messages. */
struct ResolverTime {
    /** Unix seconds (`exclude-newer`) or seconds (`cooldown`). */
    std::int64_t seconds = 0;
    /** As written: "2026-11-01", "7d". */
    std::string text;
};

struct ResolverSpec {
    /** What to do with versions that don't fit: `fallback`, `deny` or `allow`. */
    enum class Policy { Fallback, Deny, Allow };
    using Standards = Policy;
    /// What to do with dependency versions that need a newer language standard than
    /// the root uses: prefer older versions that fit (`fallback`, the default), never
    /// pick them (`deny`), or ignore standards (`allow`).
    Policy incompatible_standards = Policy::Fallback;
    /** The same choice for versions that need a newer cx than this one. */
    Policy incompatible_cx_versions = Policy::Fallback;
    /// The newest standard dependencies may need, for the root's language (default:
    /// the root's own `package.standard`).
    std::optional<int> max_standard;
    /**
     * `[resolver.constraints]`: narrows a package's versions wherever it is used, without ever
     * making it a dependency. Only the root's (workspace root's) count.
     */
    std::map<std::string, ResolverRequirement> constraints = {};
    /** `[resolver.overrides]`: replaces what every dependent asks for. Only the root's count. */
    std::map<std::string, ResolverRequirement> overrides = {};
    /** `exclude-newer`: versions published after this time aren't candidates. Only the root's counts. */
    std::optional<ResolverTime> exclude_newer = std::nullopt;
    /** `cooldown`: versions published less than this long ago aren't candidates. Only the root's counts. */
    std::optional<ResolverTime> cooldown = std::nullopt;
};

/** @brief `[dist]`: what `cx dist` builds and writes into `target/dist/`. */
struct DistSpec {
    /** Target triples `cx dist --all-targets` builds (the host only when empty). */
    std::vector<std::string> targets = {};
    /** Files or globs (relative to the package) copied into every archive, next to `bin/`. */
    std::vector<std::string> include = {};
    /** Install scripts to write: "shell" (`install.sh`) and "powershell" (`install.ps1`). */
    std::vector<std::string> installers = {};
    /** Write a CycloneDX SBOM next to the archives. */
    bool sbom = false;
    /** The profile to build (default: `release`). */
    std::optional<std::string> profile = std::nullopt;
    /** Where releases are served, in GitHub's layout (`<url>/latest/download/...`); needed by the installers. */
    std::optional<std::string> url = std::nullopt;
    /** The manifest's file name (default `dist-manifest.toml`). */
    std::optional<std::string> manifest = std::nullopt;
    /** Strip the programs (`cmake --install --strip`). */
    bool strip = false;
};

/// `[test]`: settings for `cx test`. Like profiles, only the root's
/// (the workspace root's) count.
struct TestSpec {
    /// Seconds each test (a program, or a case) may run before it counts as timed out; nullopt: no limit.
    std::optional<std::int64_t> timeout;
    /**
     * `framework`: how the package's test programs list their cases: "gtest",
     * "catch2", "doctest", "cx" or "none" (nullopt). Unlike `timeout`, each package's own counts.
     */
    std::optional<std::string> framework = std::nullopt;
};

/**
 * @brief Checks a `[test] framework` or `[test.programs.<name>] framework` value.
 *
 * @param framework The value as written
 * @param where The key, for the message (`test.framework`)
 * @return Nothing, or an error that lists the valid values
 */
Result<void> check_test_framework(std::string_view framework, std::string_view where);

/** @brief A `[[policy.exception]]`: a package the policy lets through anyway, and why. */
struct PolicyException {
    std::string package;
    /** The license expression allowed for it; nullopt with no `source` either: any license. */
    std::optional<std::string> license = std::nullopt;
    /** A source glob allowed for it. */
    std::optional<std::string> source = std::nullopt;
    std::string reason;
};

/**
 * @brief `[policy]`: rules for the dependencies that `cx audit` checks.
 *
 * Like profiles, only the root's (the workspace root's) count.
 */
struct PolicySpec {
    /** What to do with packages that have no license. */
    enum class Unlicensed { Deny, Warn, Allow };
    /** Allowed SPDX licenses; nullopt: licenses aren't checked. */
    std::optional<std::vector<std::string>> licenses = std::nullopt;
    Unlicensed unlicensed = Unlicensed::Warn;
    /** Globs over cx.lock source ids; nullopt: sources aren't checked. */
    std::optional<std::vector<std::string>> sources = std::nullopt;
    /** Packages never allowed: `name` or `name@<requirement>`. */
    std::vector<std::string> deny = {};
    /** Whether dev- and build-dependencies are checked too. */
    bool dev = true;
    std::vector<PolicyException> exceptions = {};
};

/// Orders language standards: C++98 < C++11 < ... and C90 < C99 < C11 ...
int standard_year(Language language, int standard);

/**
 * @brief Tells whether cx knows a standard of a language.
 *
 * @param language The language
 * @param standard The standard's short year (`23`, `98`)
 * @return Whether `package.standard` may be `standard` for `language`
 */
bool is_known_standard(Language language, int standard);

/**
 * @brief `[lib] modules`: optional C++ module units of the library.
 *
 * A header-only package can offer `import name;` without making every user build modules.
 */
struct ModuleUnitsSpec {
    /** Globs relative to the package root, outside `src/` (whose module units always count). */
    std::vector<std::string> files;
    /** The features that must all be on for the units to be built. */
    std::vector<std::string> required_features = {};
};

/// One `[profile.<name>]` section as written. Unset fields are inherited.
struct ProfileSpec {
    std::optional<std::string> inherits;
    std::optional<std::string> opt_level; // "0".."3", "s" or "z"
    std::optional<bool> debug;            // debug info
    std::optional<bool> lto;
    std::optional<std::vector<std::string>> sanitizers;
    /** Unity builds, and how many sources go into one (CMake's default: 8). */
    std::optional<bool> unity = std::nullopt;
    std::optional<int> unity_batch_size = std::nullopt;
    /** Reproducible output: mapped paths, a fixed date, deterministic archives and links. */
    std::optional<bool> reproducible = std::nullopt;
    /** The members' language standard instead of `package.standard` (never lower than it). */
    std::optional<int> standard = std::nullopt;
    // Added to [build]'s, after the inherited profile's.
    std::vector<std::string> defines;
    std::vector<std::string> flags;
    /** `c-flags` and `cxx-flags`: only for the sources of that language. */
    std::vector<std::string> c_flags = {};
    std::vector<std::string> cxx_flags = {};
    std::vector<std::string> link_flags;
};

/// An entry of `[package] authors`, written as in uv (PEP 621):
/// `{ name = "Ada Lovelace", email = "ada@example.com" }`. At least one is set.
struct Author {
    std::optional<std::string> name;
    std::optional<std::string> email;

    bool operator==(const Author&) const = default;
};

/// "Ada Lovelace <ada@example.com>", "Ada Lovelace" or "<ada@example.com>".
std::string to_string(const Author& author);
/// Parses the string form: "Name <email>", "Name" or "<email>" (also what
/// `git var GIT_AUTHOR_IDENT` prints, without its timestamp).
Result<Author> parse_author(std::string_view text);
/// Checks a name and an email: no `<`, `>` or `,` in the name; `local@domain` email.
Result<void> check_author(const Author& author);
/// The TOML inline table for an author: `{ name = "...", email = "..." }`.
std::string author_toml(const Author& author);

/**
 * @brief `[patch.<name>]`: a change to a dependency, from the root manifest only.
 *
 * Either unified diffs applied to whatever version the solver picks, a replacement
 * source (`path` or `git`) that doesn't make the package a dependency of the root, or
 * diffs on top of a replacement git source.
 */
struct PatchSpec {
    std::string name;
    /** The diffs, absolute (written relative to the cx.toml), in the order they apply. */
    std::vector<std::filesystem::path> files;
    /** The diffs as written in cx.toml, for messages. */
    std::vector<std::string> files_as_written;
    /** `path` or `git`: a Dependency of kind Path or Git (with `version` for plain CMake sources). */
    std::optional<Dependency> source;
};

struct Manifest {
    std::filesystem::path root; // directory containing cx.toml

    std::string name;
    std::string version = "0.1.0";
    std::optional<std::string> description;
    std::vector<Author> authors;
    std::optional<std::string> license;
    /** `package.usage`: a file (relative to the package) with usage notes for coding agents, packaged. */
    std::optional<std::string> usage;
    /// Globs that adjust which files `cx package` puts in the archive.
    std::vector<std::string> include;
    std::vector<std::string> exclude;
    /// `import std;` for this package's modules and sources (C++23, CMake 3.30+).
    bool import_std = false;
    /// The binary `cx run` runs when there are several.
    std::optional<std::string> default_run;
    Language language = Language::Cxx;
    int standard = 23; // C++ standard, or C standard when language == C
    /**
     * `package.interface-standard`: the standard the public headers need, when it is older than
     * `standard`. See public_standard().
     */
    std::optional<int> interface_standard = std::nullopt;
    /** `package.c-standard`: the standard of a C++ package's C sources; nullopt: the compiler's default. */
    std::optional<int> c_standard = std::nullopt;
    /**
     * The profile whose `standard` replaced `package.standard` in this build (members only, set by
     * apply_profile_standard()); nullopt: `standard` is `package.standard`.
     */
    std::optional<std::string> standard_profile;
    /** `package.cx-version`: the oldest cx that can build the package. */
    std::optional<Version> cx_version;
    /**
     * `package.build = "cmake"`: the package's own CMakeLists.txt builds it, and
     * cx only provides its dependencies (`cx cmake-provider`).
     */
    bool cmake_build = false;

    std::vector<Dependency> dependencies;
    std::vector<Dependency> dev_dependencies; // only used for tests
    /// [build-dependencies]: cx packages whose binaries `[[generate]]`
    /// commands run as `{bin:<package>/<binary>}`. Built for the host, never linked.
    std::vector<Dependency> build_dependencies;
    /// [features]: feature -> what it enables. Items are "other-feature",
    /// "dep:optional-dep", "dep/feature" or the name of an optional dependency.
    std::map<std::string, std::vector<std::string>> features;
    BuildSettings build;
    /** `[lints]` as written (or inherited with `workspace = true`); nullopt: none. See effective_lints(). */
    std::optional<LintsSpec> lints = std::nullopt;
    LibraryKind library_kind = LibraryKind::Static;
    /** `[lib] links`: the native library this package is (`z` for zlib); one build has at most one of each. */
    std::optional<std::string> links = std::nullopt;
    /**
     * `[lib] modules`: module units outside `src/` (globs relative to the package), part of the
     * library only while all of `required_features` are enabled; nullopt: none.
     */
    std::optional<ModuleUnitsSpec> lib_modules = std::nullopt;
    std::vector<TargetSpec> bins;
    std::vector<TargetSpec> examples;
    std::vector<TargetSpec> benches;
    /** `[[fuzz]]`: libFuzzer targets outside `fuzz/`, or their `required-features`. */
    std::vector<TargetSpec> fuzz_targets;
    /** `[test.programs.<name>]`: a test program's own `framework` (in `harness`). */
    std::vector<TargetSpec> tests = {};
    /// [profile.<name>]: only the root package's count.
    std::map<std::string, ProfileSpec> profiles;
    ToolchainSpec toolchain;
    std::map<std::string, PlatformSpec> platforms; // [target.<triple>]
    /** `[target.<key>.build]`, in key order. */
    std::vector<TargetBuildSpec> target_builds = {};
    /** `package.publish`: false keeps `cx publish` (and `--workspace`) from publishing the package. */
    bool publish = true;
    /** `package.freestanding`: the package builds without a hosted C or C++ library. */
    bool freestanding = false;
    std::vector<GeneratorSpec> generators;          // [[generate]]
    /** `[[resource]]`: files copied next to the programs, in order. */
    std::vector<ResourceSpec> resources = {};
    ResolverSpec resolver;                          // [resolver]
    /** `[patch.<name>]`: only the root's (the workspace root's) count, like its profiles. */
    std::map<std::string, PatchSpec> patches;
    TestSpec test;                                  // [test]
    /** `[policy]`: only the root's (the workspace root's) counts. */
    std::optional<PolicySpec> policy = std::nullopt;
    /** `[dist]`: release archives of the package's programs (`cx dist`). */
    std::optional<DistSpec> dist = std::nullopt;
    /** `[package.metadata]`: tables for other tools, never interpreted (apart from `cx`). */
    std::optional<toml::Table> metadata = std::nullopt;
    /** `[package.metadata.cx]`, parsed. */
    MetadataCx metadata_cx = {};

    /** What the build script added when it last ran in this build (see ScriptSettings). */
    ScriptSettings script = {};

    /// Whether building the package runs its own code: generators, a build.cmake or a build script.
    [[nodiscard]] bool has_build_scripts() const;
    /**
     * @brief The package's build script: `build.c`, `build.cc`, `build.cpp` or `build.cxx` at its root.
     *
     * @return The first of them that exists, or nullopt
     */
    [[nodiscard]] std::optional<std::filesystem::path> build_script_file() const;
    /// [workspace], when this is a workspace's root manifest.
    std::optional<WorkspaceSpec> workspace;
    /// A workspace root without [package]: it only lists members.
    bool is_virtual = false;
    /// Set only on the manifest cx builds to resolve a whole workspace (see
    /// workspace.hpp): the names of its members, which are its dependencies.
    std::vector<std::string> workspace_members;

    [[nodiscard]] bool is_workspace_resolution() const { return !workspace_members.empty(); }

    /** The standard the public headers need: what a dependent must at least compile with. */
    [[nodiscard]] int public_standard() const { return interface_standard.value_or(standard); }
    [[nodiscard]] std::filesystem::path manifest_path() const { return root / kManifestName; }
    [[nodiscard]] std::filesystem::path lockfile_path() const { return root / kLockfileName; }
    [[nodiscard]] std::filesystem::path target_dir() const { return root / "target"; }
};

/**
 * @brief Parses a `package.cx-version`: `major.minor[.patch]`, meaning that version or newer.
 *
 * @param text The value as written, such as "1.2"
 * @return The version (missing parts are 0), or an error for anything else (ranges too)
 */
Result<Version> parse_cx_version(std::string_view text);

/**
 * @brief The version of the running cx (`CX_VERSION`), without pre-release parts.
 *
 * @return The running cx's release version
 */
Version running_cx_version();

/**
 * @brief Formats a `cx-version` the way users write it: "1.2", or "1.2.3" with a patch.
 *
 * @param version The minimum cx version
 * @return The short form
 */
std::string cx_version_text(const Version& version);

/**
 * @brief Checks that the running cx is at least the version a package asks for.
 *
 * @param package The package's name, for the message
 * @param required Its `package.cx-version`
 * @param running The running cx's version
 * @return Nothing, or an error telling the user to update cx
 */
Result<void> check_cx_version(std::string_view package, const Version& required, const Version& running);

/**
 * @brief The newest cx version that introduced a `cx.toml` key the manifest uses.
 *
 * Built from a table of "key -> the cx version that introduced it"; keys older than
 * that table count as 1.0.
 *
 * @param manifest The parsed manifest
 * @return The version, and the key that needs it ("" when nothing newer than 1.0 is used)
 */
std::pair<Version, std::string> needed_cx_version(const Manifest& manifest);

/**
 * @brief The warnings a package's own code gets: its `[lints]`, else the default level (`none`
 *        with `build.warnings = false`).
 *
 * @param manifest The package
 * @return The lints that apply
 */
LintsSpec effective_lints(const Manifest& manifest);

/// Parses `<dir>/cx.toml`.
Result<Manifest> load_manifest(const std::filesystem::path& dir);

/// Parses manifest text as if it were `<root>/cx.toml` (`cx init --from --dry-run`).
Result<Manifest> parse_manifest(std::string_view text, const std::filesystem::path& root);

/// Parses `[toolchain]` (shared by cx.toml and the config files). `where` names the file.
Result<ToolchainSpec> parse_toolchain(const toml::Table& table, std::string_view where);

/// Parses one `[target.<triple>]`; relative paths are relative to `base`. With
/// `in_manifest`, the table may also have `dependencies` and `dev-dependencies`
/// (parsed separately).
Result<PlatformSpec> parse_platform(const toml::Table& table, std::string_view triple,
                                    const std::filesystem::path& base, std::string_view where,
                                    bool in_manifest = false);

/// The `[dependencies]`-style section a dependency is declared in, for messages and
/// edits: "dependencies", "dev-dependencies", or "target.'cfg(unix)'.dependencies".
std::string dependency_section(const Dependency& dep, bool dev);

/// The `{bin:<package>/<binary>}` placeholders in a generator argument, as (package, binary).
std::vector<std::pair<std::string, std::string>> bin_placeholders(std::string_view text);

/// Valid target triples: letters, digits, `-`, `_` and `.`.
bool is_valid_triple(std::string_view triple);

/// Walks up from `start` (inclusive) to the nearest directory whose cx.toml has [workspace].
std::optional<std::filesystem::path> find_workspace_root(const std::filesystem::path& start);

/// Walks up from `start` to find the nearest directory containing cx.toml.
std::optional<std::filesystem::path> find_project_root(const std::filesystem::path& start);

/// Valid feature names: letters, digits, `-`, `_` and `+`, starting with a letter or digit.
bool is_valid_feature_name(std::string_view name);

/**
 * @brief Whether a text is a plain name: letters, digits, `-` and `_`, starting with a letter, at
 *        most 64 characters.
 *
 * Targets, profiles, users, teams and the two parts of a scoped package name are plain names.
 *
 * @param name The text
 * @return True for a valid name
 */
bool is_valid_name(std::string_view name);

/**
 * @brief Whether a text is a package name: a plain name, or a scoped one, `<scope>/<name>`.
 *
 * @param name The text
 * @return True for a valid name whose scope, if any, isn't reserved
 */
bool is_valid_package_name(std::string_view name);

/**
 * @brief What is wrong with an invalid package name, for error messages.
 *
 * @param name A name that is_valid_package_name() refuses
 * @return The rule it breaks, e.g. "use letters, digits, ..."
 */
std::string package_name_rule(std::string_view name);

/**
 * @brief The scope of a package name.
 *
 * @param name The package name
 * @return "acme" for `acme/zlib`, "" for `zlib`
 */
std::string_view package_scope(std::string_view name);

/**
 * @brief A package name without its scope, which names its `src/main` program.
 *
 * @param name The package name
 * @return "zlib" for `acme/zlib` and for `zlib`
 */
std::string_view package_base_name(std::string_view name);

/**
 * @brief A package name as one path component, for files, directories and ctest names.
 *
 * Names have no dots, so `acme.zlib` never clashes with another package's.
 *
 * @param name The package name
 * @return "acme.zlib" for `acme/zlib`, "zlib" for `zlib`
 */
std::string package_file_name(std::string_view name);

/**
 * @brief Splits `<package>/<rest>`, where the package may be scoped and the rest has no `/`
 *        before a `=`: feature items (`fmt/color`, `acme/zlib/KEY=a/b`) and `{bin:...}`.
 *
 * @param text The text
 * @return The package and the rest, or nullopt without a `/`
 */
std::optional<std::pair<std::string_view, std::string_view>> split_package_item(std::string_view text);

/**
 * @brief The CMake target of a package's library, as other CMake code names it.
 *
 * @param name The package name
 * @return "fmt::fmt" for `fmt`, "acme::zlib" for `acme/zlib`
 */
std::string library_alias(std::string_view name);

/// A package name turned into a valid C/CMake identifier ("my-lib" -> "my_lib", "acme/zlib" -> "acme_zlib").
std::string to_identifier(std::string_view name);

} // namespace cx
