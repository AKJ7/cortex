/**
 * @file toolchain.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Resolves `[toolchain]` and `[target.<triple>]` into the compilers and CMake arguments of a build.
 */
#pragma once

// Toolchains and cross-compilation (roadmap 07): `[toolchain]` picks compilers,
// `[target.<triple>]` describes another platform for `--target <triple>`. Both can
// be in cx.toml or the configuration files; CC and CXX in the environment win over
// both, then the configuration files, then cx.toml. `compiler` (roadmap 30) picks both
// compilers at once: a managed release from compilers.hpp, "msvc" or "system".

#include "cx/buildsys/compilers.hpp"
#include "cx/config/config.hpp"
#include "cx/project/manifest.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cx {

struct Toolchain {
    std::optional<std::string> triple;        // `--target`
    std::optional<std::filesystem::path> cc;  // resolved in PATH
    std::optional<std::filesystem::path> cxx;
    std::optional<std::string> min_version;
    std::optional<std::filesystem::path> toolchain_file;
    std::optional<std::filesystem::path> sysroot;
    std::vector<std::string> runner;          // prefix for running target programs
    /** `[target.<triple>] cmake-defines` (roadmap 56): passed as `-D<KEY>=<VALUE>`. */
    std::map<std::string, std::string> cmake_defines;
    /** The effective `toolchain.compiler` ("system" when none is set). */
    compilers::Spec compiler;
    /** Where `compiler` comes from, e.g. "`toolchain.compiler` in cx.toml" ("" for the default). */
    std::string compiler_origin;
    /** The managed release that provides `cc`/`cxx`, if any. */
    std::optional<compilers::Installed> managed;
    /** Where `cc` and `cxx` come from: "CC", "toolchain.cc", "toolchain.compiler", ... */
    std::string cc_key;
    std::string cxx_key;

    /// The `-D` arguments for configuring (part of the configure stamp).
    [[nodiscard]] std::vector<std::string> cmake_args() const;
    /// target/<profile>/, or target/<triple>/<profile>/ with `--target`.
    [[nodiscard]] std::filesystem::path output_dir(const std::filesystem::path& target_dir,
                                                   std::string_view profile) const;
};

/**
 * @brief Resolves the toolchain for a build.
 *
 * @param root The root manifest (whose `[toolchain]` and `[target.*]` count)
 * @param config The configuration, whose sections win per field
 * @param triple `--target`, if given
 * @param fetch Whether a managed compiler that isn't installed may be downloaded
 * @return The toolchain, or an error for an unknown `triple`, a configured compiler that
 *         isn't in PATH, or a managed compiler that can't be installed
 */
Result<Toolchain> resolve_toolchain(const Manifest& root, const config::Config& config,
                                    const std::optional<std::string>& triple,
                                    compilers::Fetch fetch = compilers::Fetch::Download);

} // namespace cx
