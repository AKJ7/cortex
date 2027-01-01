/**
 * @file build_model.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The build plan: every target of a resolution, what it is made of and what it needs,
 *        decided once for both build backends.
 *
 * `cmake_gen` writes these decisions as CMake, `ninja_gen` as compile and link commands;
 * keeping them here means the two backends never disagree about them. The plan states intent
 * ("warnings on", "C++23", "position-independent"), never flags: turning it into flags is each
 * backend's job. Settings carry CMake's scopes (`PRIVATE`, `PUBLIC`, `INTERFACE`) and where
 * they came from; usage() is what a target gets from its links, as CMake's usage requirements.
 */
#pragma once

#include "cx/project/layout.hpp"
#include "cx/resolve/resolver.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::build_model {

/**
 * @brief Scans the layout of the root (or the workspace's members) and every native dependency.
 *
 * Generated sources (`[[generate]]`) are added to each layout.
 *
 * @param resolution The resolved graph
 * @param with_root Whether to scan the root package too (not for `cx cmake-provider`)
 * @return The layouts by package name, or an error from scanning one
 */
Result<std::map<std::string, PackageLayout>> scan_layouts(const Resolution& resolution, bool with_root = true);

/**
 * @brief The dependencies of a package's library that are part of its interface.
 *
 * A dependency is public when it says `public = true`, private with `public = false`, and
 * otherwise public only when the package's `include/` headers include one of its headers.
 * With `warn`, a package that relies on that guess is told to say so in its cx.toml.
 *
 * @param resolution The resolved graph
 * @param manifest The package's manifest
 * @param layout Its layout
 * @param deps Its resolved dependencies
 * @param warn Whether to warn about guessed public dependencies (members)
 * @return The public dependencies' names, or an error from reading the headers
 */
Result<std::set<std::string>> public_dependencies(const Resolution& resolution, const Manifest& manifest,
                                                  const PackageLayout& layout, const std::vector<std::string>& deps,
                                                  bool warn);

/**
 * @brief The files a `[[generate]]` step's `inputs` name today.
 *
 * Files below `target/` and `.git/` never count.
 *
 * @param manifest The package whose generator it is
 * @param inputs Globs relative to the package's root
 * @return The matching files, sorted as the directory listing returns them
 */
std::vector<std::filesystem::path> generator_inputs(const Manifest& manifest, const std::vector<std::string>& inputs);

/** @brief Who a setting applies to, with CMake's meaning: Public is Private plus Interface. */
enum class Scope { Private, Public, Interface };

/** @brief A setting, who it applies to, and where it comes from (for messages and `cx why`). */
template <typename T>
struct Scoped {
    T value;
    Scope scope = Scope::Private;
    std::string origin = {};
};

/** @brief An include directory. */
struct Include {
    /** Absolute, or relative to the build tree with `in_build_tree` (export headers, resources). */
    std::filesystem::path dir;
    /** Searched as a system directory: warnings in its headers are hidden. */
    bool system = false;
    bool in_build_tree = false;

    bool operator==(const Include&) const = default;
};

/** @brief A language standard a target compiles with. */
struct Standard {
    Language language = Language::Cxx;
    int year = 0;
};

/** @brief Something a target links. */
struct Link {
    enum class Kind {
        /** Another target of the plan, by id. */
        Target,
        /** A package cx doesn't build itself (system, plain CMake, vcpkg, ...), by name. */
        Package,
        /** A `link-libraries` item, as written. */
        Library,
    };
    Kind kind = Kind::Target;
    std::string name;
    /** The dependency it comes from, for Target and Package links. */
    std::string package = {};
};

/** @brief Whether a target gets the members' warnings. */
enum class Warnings { Off, On, CAndCxxOnly };

/** @brief A target's own settings, each with its scope. */
struct TargetSettings {
    std::vector<Scoped<std::string>> defines = {};
    std::vector<Scoped<Include>> includes = {};
    std::vector<Scoped<Standard>> standards = {};
    std::vector<Scoped<Link>> links = {};
    /** `[build] flags`, as written. */
    std::vector<Scoped<std::string>> flags = {};
    /** `[build] c-flags` and `cxx-flags`: for the C or the C++ sources only, after `flags`. */
    std::vector<Scoped<std::string>> c_flags = {};
    std::vector<Scoped<std::string>> cxx_flags = {};
    /** `[build] link-flags`, as written. */
    std::vector<Scoped<std::string>> link_options = {};
    Warnings warnings = Warnings::Off;
    /** The lints the warnings are, when they are on. */
    LintsSpec lints = {};
    bool position_independent = false;
    /** Symbols hidden unless exported (shared libraries). */
    bool hidden_visibility = false;
    /** `import std`, and for whom. */
    std::optional<Scope> import_std = std::nullopt;
    /** `[build.sycl]` applies. */
    bool sycl = false;
    /** The standard of the target's CUDA and HIP sources (`[build.cuda] standard`, else the package's; CUDA at most
     * 20). */
    std::optional<int> cuda_standard = std::nullopt;
    std::optional<int> hip_standard = std::nullopt;
};

/** @brief What a target is. */
enum class TargetKind { StaticLibrary, SharedLibrary, InterfaceLibrary, Executable };

/** @brief What a target is for. */
enum class Role { Library, Bin, Example, Bench, Test, Fuzz, Tool };

/** @brief The build group a target belongs to. */
enum class Group {
    /** The default build: members' libraries and binaries. */
    Default,
    /** Built only when something needs it: dependencies' libraries and build-dependencies' programs. */
    OnDemand,
    Tests,
    Examples,
    Benches,
    Fuzz,
};

/** @brief A source file and how it compiles. */
struct Source {
    enum class Kind { C, Cxx, Cuda, Hip, ModuleUnit };
    std::filesystem::path file;
    Kind kind = Kind::Cxx;
    /** Written by a `[[generate]]` step. */
    bool generated = false;
};

/** @brief A `[[resource]]` file copied next to a program. */
struct ProgramResource {
    /** Relative to the program's directory; a dependency's files below `<dependency>/`. */
    std::string destination;
    std::filesystem::path source;
    /** The package whose `[[resource]]` it is. */
    std::string package;
};

/** @brief A package's generated `<name>/resources.h(pp)` (resources.hpp). */
struct ResourceHeader {
    std::string package;
    Language language = Language::Cxx;
    bool member = false;
};

/** @brief One target of the plan. */
struct PlannedTarget {
    /** The name CMake uses: `cx_fmt`, `cx_app_bin`, `cx_test_parser`. */
    std::string id;
    TargetKind kind = TargetKind::StaticLibrary;
    Role role = Role::Library;
    std::string package;
    /** The program's name (`Target::name`), or the package's for libraries. */
    std::string name;
    /** The package's root and manifest. */
    std::filesystem::path root;
    std::filesystem::path manifest;
    /** The package's language (precompiled headers), and the language that links the target. */
    Language language = Language::Cxx;
    Language link_language = Language::Cxx;
    /** A workspace member's (or the root's) target. */
    bool member = false;
    std::vector<Source> sources = {};
    TargetSettings settings = {};
    Group group = Group::Default;
    /** The profile's opt-level, debug info, defines, flags and link flags apply (members). */
    bool profile_settings = false;
    /** Why the target isn't built ("requires the features ..."), kept so every backend can say so. */
    std::optional<std::string> skipped = std::nullopt;
    /** `[build] precompiled-headers` as written (`<vector>`, or relative to `root`). */
    std::vector<std::string> precompiled_headers = {};
    /** The target whose precompiled header this one reuses (a static library's, for its programs). */
    std::optional<std::string> reuse_pch_from = std::nullopt;
    /** Compiled as a unity build. */
    bool unity = false;
    /** `<name>/export.h(pp)`, written for exactly one library target of a package; "" for none. */
    std::string export_header = {};
    /** The macro defined while the export header's library is built (`cx_app_EXPORTS`). */
    std::string export_symbol = {};
    /** Tests: `[test] framework` (nullopt or "none": one test), and the ctest name. */
    std::optional<std::string> harness = std::nullopt;
    std::string test_name = {};
    /** Executables: below the output directory (`examples`, `benches`, `fuzz`, or ""). */
    std::string output_subdir = {};
    /** Executables find the package's shared library next to them (RPATH `$ORIGIN`). */
    bool rpath_origin = false;
    /** `[[resource]]` files reach this program. */
    bool resources = false;
    /** What is copied next to this program: its package's entries that apply, and its cx dependencies' files. */
    std::vector<ProgramResource> program_resources = {};
};

/** @brief A `[[generate]]` step. */
struct PlannedGenerator {
    std::string package;
    /** `{out}` and `{root}` replaced; `{bin:<package>/<binary>}` left for the backend. */
    std::vector<std::string> command;
    std::vector<std::filesystem::path> inputs;
    std::vector<std::filesystem::path> outputs;
    std::filesystem::path working_dir;
    std::filesystem::path manifest;
};

/** @brief Everything a build is made of. */
struct Plan {
    /** In dependency order: a target's links come before it. */
    std::vector<PlannedTarget> targets;
    std::vector<PlannedGenerator> generators;
    /** The workspace's members (or the root). */
    std::vector<std::string> members;
    /** Build-dependencies, whose programs generators run. */
    std::vector<std::string> tools;
    /** Dependencies cx doesn't build itself (system, vcpkg, plain CMake, ...): CMake provides them. */
    std::vector<std::string> external_packages;
    /** The GPU runtimes targets link (`CUDA::cudart_static`, `hip::host`), which CMake provides too. */
    std::vector<std::string> gpu_runtimes;
    /**
     * Artifact-cache identities of dependencies: everything cx knows about a package's inputs, hashed;
     * nullopt for packages that are never cached.
     */
    std::map<std::string, std::optional<std::string>> identities;
    /** The root's (or the workspace's) cx.toml. */
    std::filesystem::path manifest;
    /** The packages with `[[resource]]` files, whose header is generated. */
    std::vector<ResourceHeader> resource_headers;
    /** What `cx install` copies for the members' binaries: a file and its directory below the prefix. */
    std::vector<std::pair<std::filesystem::path, std::string>> installed_resources;
    /** Why the Ninja backend can't build this plan, recorded while planning. */
    std::vector<std::string> unsupported_by_ninja;

    /** The target with an id. */
    [[nodiscard]] std::optional<std::reference_wrapper<const PlannedTarget>> find(std::string_view id) const;
    /** A package's library target (the static one of `kind = "both"`). */
    [[nodiscard]] std::optional<std::reference_wrapper<const PlannedTarget>> library(std::string_view package) const;
};

/** @brief How to plan. */
struct PlanOptions {
    /** The members; nullopt for the resolution's own (none for a host or provider build). */
    std::optional<std::vector<std::string>> members = std::nullopt;
    /** The profile's `unity`. */
    bool unity = false;
    /** Warn members whose public dependencies are only guessed from their headers. */
    bool warn = true;
};

/**
 * @brief Plans a build.
 *
 * Members are told when a dependency is public only because their headers include it.
 *
 * @param resolution The resolved graph
 * @param layouts Every package's layout (scan_layouts())
 * @param options The profile's settings that change targets
 * @return The plan, or an error for a package cx can't build
 */
Result<Plan> plan(const Resolution& resolution, const std::map<std::string, PackageLayout>& layouts,
                  const PlanOptions& options = {});

/** @brief What a target gets from its links: CMake's usage requirements, transitively. */
struct Usage {
    std::vector<std::string> defines;
    std::vector<Include> includes;
    std::map<Language, int> standards;
    bool import_std = false;
    /** Interface compile options. */
    std::vector<std::string> flags;
    /** Interface compile options for the C or the C++ sources only. */
    std::vector<std::string> c_flags = {};
    std::vector<std::string> cxx_flags = {};
};

/**
 * @brief The usage requirements a target gets from its links.
 *
 * Each linked target gives its Public and Interface settings and, through its Public and
 * Interface links, theirs; first occurrences win. Packages the plan doesn't build (Link::Kind::Package)
 * give what `external` says, at the same place in that order.
 *
 * @param plan The plan
 * @param target A target of it
 * @param external What users of a package the plan doesn't build get; empty: nothing
 * @return What it gets
 */
Usage usage(const Plan& plan, const PlannedTarget& target,
            const std::function<std::optional<Usage>(const std::string&)>& external = {});

/**
 * @brief The targets a target links, directly or through other libraries, whatever their scope.
 *
 * Static libraries pass every dependency on to the link, so this is the link line's closure.
 *
 * @param plan The plan
 * @param target A target of it
 * @return The ids, dependents before their dependencies
 */
std::vector<std::string> link_closure(const Plan& plan, const PlannedTarget& target);

} // namespace cx::build_model
