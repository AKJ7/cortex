/**
 * @file layout.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The targets of a package, found by its directory layout.
 *
 * The conventional layout of a cx package (roadmap 04):
 *
 *   include/                 public headers
 *   src/main.{c,cpp}         the binary named after the package
 *   src/bin/<name>.cpp       one binary per file
 *   src/bin/<name>/main.cpp  one binary per directory (every source in it)
 *   src/.../<file>.cpp       everything else, at any depth: library sources
 *   src/.../<file>.cppm      C++20 module interface units of the library (also .ixx)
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
     * A bench's `harness` (roadmap 57) or a test program's `framework` (roadmap 58), as
     * written in cx.toml; nullopt: none set ("none" for tests, detected for benches).
     */
    std::optional<std::string> harness = std::nullopt;
};

/// "binary", "example", "bench", "test" or "fuzz".
std::string_view to_string(Target::Kind kind);

struct PackageLayout {
    std::vector<std::filesystem::path> library_sources;
    /// C++20 module interface units in src/ (.cppm, .ixx, ...), part of the library.
    std::vector<std::filesystem::path> module_units;
    std::vector<Target> targets; // sorted by kind, then name
    bool has_include_dir = false;
    bool has_src_dir = false;
    bool uses_c = false;
    bool uses_cxx = false;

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

/// Adds the C and C++ sources that `[[generate]]` writes to the library sources.
void add_generated_sources(PackageLayout& layout, const Manifest& manifest, const std::filesystem::path& gen_dir);

/// Whether a file is a C or C++ source file (by extension).
bool is_source_file(const std::filesystem::path& file);

/// ".exe" on Windows, "" elsewhere.
std::string_view executable_suffix();

/// Where a built executable ends up: target/<profile>/<name>, with examples in
/// examples/, benchmarks in benches/ and fuzz targets in fuzz/ below it. (Tests stay in the build tree.)
std::filesystem::path executable_path(const std::filesystem::path& output_dir, const Target& target);

/// Whether every required feature of `target` is in `enabled`.
bool features_enabled(const Target& target, const std::vector<std::string>& enabled);

} // namespace cx
