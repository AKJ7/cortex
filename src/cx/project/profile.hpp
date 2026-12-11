/**
 * @file profile.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Build profiles: the built-in ones and `[profile.<name>]`, resolved.
 *
 * `debug` and `release` are built in (roadmap 03), and so are `coverage` (roadmap 35:
 * `debug` with coverage instrumentation) and `fuzz` (roadmap 36: `debug` at `-O1` with
 * the address and undefined-behavior sanitizers, for libFuzzer). `[profile.<name>]`
 * adjusts them or defines new ones that inherit from another profile.
 */
#pragma once

#include "cx/project/manifest.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace cx {

/// A profile with its inheritance chain applied.
struct Profile {
    std::string name;            // also the directory name: target/<name>/
    bool optimized_base = false; // inherits from `release` (CMake's Release) rather than `debug`
    std::string opt_level;       // "0".."3", "s" or "z"
    bool debug = true;           // debug info
    bool lto = false;            // applies to every package
    std::vector<std::string> sanitizers; // apply to every package
    /** Built with coverage instrumentation: `coverage` or a profile inheriting from it. */
    bool coverage = false;
    /** Instrument dependencies too (`cx test --coverage --include-deps`); never from cx.toml. */
    bool coverage_all = false;
    /** Built for libFuzzer: `fuzz` or a profile inheriting from it. */
    bool fuzz = false;
    /** Unity builds of the root's targets (roadmap 39): `[build] unity`, else the profile's `unity`. */
    bool unity = false;
    /** Sources per unity batch; 0 is CMake's default. */
    int unity_batch_size = 0;
    /** Reproducible output (roadmap 52); applies to every package, like `sanitizers`. */
    bool reproducible = false;
    // Root package only, after [build]'s.
    std::vector<std::string> defines;
    std::vector<std::string> flags;
    std::vector<std::string> link_flags;

    /// "Debug" or "Release": the CMake build type, which sets the flags of dependencies.
    [[nodiscard]] std::string_view cmake_build_type() const { return optimized_base ? "Release" : "Debug"; }
    /// Whether opt-level or debug differ from what the CMake build type already gives.
    [[nodiscard]] bool overrides_opt_level() const;
    [[nodiscard]] bool overrides_debug() const;
    /// "optimized + debuginfo" style summary for the `Finished` line.
    [[nodiscard]] std::string describe() const;
};

/// Resolves `name` against the manifest's [profile.*] sections. Fails for unknown
/// profiles and inheritance cycles.
Result<Profile> resolve_profile(const Manifest& manifest, std::string_view name);

/**
 * @brief Whether `name` is one of the profiles cx defines itself.
 *
 * @param name A profile name
 * @return True for `debug`, `release`, `coverage` and `fuzz`
 */
bool is_builtin_profile(std::string_view name);

/// Valid profile names: letters, digits, `-` and `_`, starting with a letter, and not
/// a directory cx already uses under target/ (`cx`, `package`).
bool is_valid_profile_name(std::string_view name);

/// The sanitizers cx knows how to enable.
bool is_known_sanitizer(std::string_view name);

} // namespace cx
