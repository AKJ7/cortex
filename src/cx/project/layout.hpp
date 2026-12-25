/**
 * @file layout.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The targets of a package, found by its directory layout.
 *
 * The conventional layout of a cx package:
 *
 *   include/                 public headers
 *   src/main.{c,cpp}         the binary named after the package
 *   src/bin/<name>.cpp       one binary per file
 *   src/bin/<name>/main.cpp  one binary per directory (every source in it)
 *   src/.../<file>.cpp       everything else, at any depth: library sources
 *   src/.../<file>.cppm      C++20 module interface units of the library (also .ixx)
 *   src/.../<file>.cu        CUDA sources (`.hip`: HIP), compiled as such wherever C++ sources may be
 *   examples/<name>.cpp      examples (also examples/<name>/main.cpp)
 *   benches/<name>.cpp       benchmarks (also benches/<name>/main.cpp)
 *   fuzz/<name>.cpp          libFuzzer targets (also fuzz/<name>/main.cpp); fuzz/corpus/ holds inputs
 *   tests/<name>.{c,cpp}     one test executable per file (also tests/<name>/main.cpp)
 *
 * `[[bin]]`, `[[example]]`, `[[bench]]` and `[[fuzz]]` in cx.toml add targets elsewhere, or
 * set `required-features` on the ones found here.
 */
#pragma once

#include "cx/project/manifest.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx {

struct Target {
    enum class Kind { Bin, Example, Bench, Test, Fuzz };

    Kind kind = Kind::Bin;
    std::string name;
    std::vector<std::filesystem::path> sources = {};
    std::vector<std::string> required_features = {};
    bool is_main = false; // src/main.*: the package's own binary
    /**
     * A bench's `harness` or a test program's `framework`, as
     * written in cx.toml; nullopt: none set ("none" for tests, detected for benches).
     */
    std::optional<std::string> harness = std::nullopt;
};

/// "binary", "example", "bench", "test" or "fuzz".
std::string_view to_string(Target::Kind kind);

/** @brief One file of a `[[resource]]` entry, and where it goes. */
struct ResourceFile {
    /** The file, absolute. */
    std::filesystem::path source;
    /** Relative to the program's directory, `/`-separated: the entry's `to`, then the path below the glob's directory.
     */
    std::string destination;
    /** The entry's index in `Manifest::resources`. */
    std::size_t entry = 0;
};

struct PackageLayout {
    std::vector<std::filesystem::path> library_sources;
    /// C++20 module interface units in src/ (.cppm, .ixx, ...), part of the library, plus the
    /// `[lib] modules` units once add_optional_module_units() found their features on.
    std::vector<std::filesystem::path> module_units;
    /** `[lib] modules`' units, sorted; part of the library only through add_optional_module_units(). */
    std::vector<std::filesystem::path> optional_module_units = {};
    std::vector<Target> targets; // sorted by kind, then name
    bool has_include_dir = false;
    bool has_src_dir = false;
    bool uses_c = false;
    bool uses_cxx = false;
    /** Whether any source (library or target) is CUDA (`.cu`). */
    bool uses_cuda = false;
    /** Whether any source is HIP (`.hip`). */
    bool uses_hip = false;
    /** The files of `[[resource]]`, sorted by destination. */
    std::vector<ResourceFile> resources = {};

    [[nodiscard]] bool has_library() const {
        return !library_sources.empty() || !module_units.empty() || has_include_dir;
    }
    /// Whether the library has anything to compile (sources or modules).
    [[nodiscard]] bool compiles_library() const { return !library_sources.empty() || !module_units.empty(); }
    [[nodiscard]] std::vector<const Target*> of(Target::Kind kind) const;
    [[nodiscard]] const Target* find(Target::Kind kind, std::string_view name) const;
};

Result<PackageLayout> scan_layout(const Manifest& manifest);

/// Where a package's `[[generate]]` outputs go: target/cx/gen/<package>/ of the
/// project being built (`target_dir` is the root's target/).
std::filesystem::path generated_dir(const std::filesystem::path& target_dir, std::string_view package);

/// Adds the C and C++ sources that `[[generate]]` writes, and those a build script added, to the
/// library sources.
void add_generated_sources(PackageLayout& layout, const Manifest& manifest, const std::filesystem::path& gen_dir);

/// Whether a file is a C, C++, CUDA or HIP source file (by extension).
bool is_source_file(const std::filesystem::path& file);

/** @brief The GPU languages cx compiles. */
enum class GpuLanguage { Cuda, Hip };

/**
 * @brief The GPU language of a source file, by extension.
 *
 * @param file The file
 * @return CUDA for `.cu`, HIP for `.hip`, nullopt for anything else
 */
std::optional<GpuLanguage> gpu_language(const std::filesystem::path& file);

/**
 * @brief The GPU languages a layout uses, as index entries list them.
 *
 * @param layout The layout
 * @return "cuda" and/or "hip", sorted
 */
std::vector<std::string> gpu_languages(const PackageLayout& layout);

/**
 * @brief Leaves out the GPU sources whose `[build.cuda]`/`[build.hip]` `required-features` aren't all enabled.
 *
 * Library sources of that language are dropped and the language counts as unused, so the
 * build needs no toolkit for it. Programs with such sources already require the features
 * (scan_layout() adds them), so they are skipped by the usual feature check.
 *
 * @param layout The package's layout
 * @param manifest The package's manifest
 * @param features The package's enabled features
 */
void drop_disabled_gpu_sources(PackageLayout& layout, const Manifest& manifest,
                               const std::vector<std::string>& features);

/**
 * @brief Adds `[lib] modules`' units to the library's when all its `required-features` are on.
 *
 * Without the features the package builds as if they didn't exist: a header-only package stays
 * an INTERFACE library and needs no module support from CMake or the compiler.
 *
 * @param layout The package's layout, from scan_layout()
 * @param manifest The package's manifest
 * @param features The package's enabled features
 */
void add_optional_module_units(PackageLayout& layout, const Manifest& manifest,
                               const std::vector<std::string>& features);

/**
 * @brief The directories CMake's `CXX_MODULES` file set is relative to.
 *
 * `src/` for the units in it, the directory of each other unit, then only those not inside another.
 *
 * @param layout The package's layout
 * @param root The package's root directory
 * @return The base directories, sorted
 */
std::vector<std::filesystem::path> module_base_dirs(const PackageLayout& layout, const std::filesystem::path& root);

/**
 * @brief Expands the globs of a package's `[[resource]]` entries.
 *
 * A file goes to the entry's `to`, followed by its path below the glob's directory: the
 * components before the first one with a wildcard, or for a glob without wildcards, the
 * directory it names or the file's parent. So `assets/` followed by `**` puts
 * `assets/fonts/a.ttf` at `<to>/fonts/a.ttf`.
 *
 * @param manifest The package
 * @return The files, sorted by destination; an error for a glob without wildcards that
 *         matches nothing, or for two entries that put different files at the same place for
 *         the same program
 */
Result<std::vector<ResourceFile>> expand_resources(const Manifest& manifest);

/**
 * @brief Whether a `[[resource]]` entry goes next to a program of its own package.
 *
 * @param spec The entry
 * @param target The program
 * @return True when the entry has no `targets`, or names this program
 */
bool resource_applies(const ResourceSpec& spec, const Target& target);

/// ".exe" on Windows, "" elsewhere.
std::string_view executable_suffix();

/// Where a built executable ends up: target/<profile>/<name>, with examples in
/// examples/, benchmarks in benches/ and fuzz targets in fuzz/ below it. (Tests stay in the build tree.)
std::filesystem::path executable_path(const std::filesystem::path& output_dir, const Target& target);

/// Whether every required feature of `target` is in `enabled`.
bool features_enabled(const Target& target, const std::vector<std::string>& enabled);

} // namespace cx
