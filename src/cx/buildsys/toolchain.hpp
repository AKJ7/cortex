#pragma once

// Toolchains and cross-compilation (roadmap 07): `[toolchain]` picks compilers,
// `[target.<triple>]` describes another platform for `--target <triple>`. Both can
// be in cx.toml or the configuration files; CC and CXX in the environment win over
// both, then the configuration files, then cx.toml.

#include "cx/config/config.hpp"
#include "cx/project/manifest.hpp"

#include <filesystem>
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

    /// The `-D` arguments for configuring (part of the configure stamp).
    [[nodiscard]] std::vector<std::string> cmake_args() const;
    /// target/<profile>/, or target/<triple>/<profile>/ with `--target`.
    [[nodiscard]] std::filesystem::path output_dir(const std::filesystem::path& target_dir,
                                                   std::string_view profile) const;
};

/// Resolves the toolchain for a build. Fails for an unknown `triple`, and for a
/// configured compiler that isn't in PATH.
Result<Toolchain> resolve_toolchain(const Manifest& root, const config::Config& config,
                                    const std::optional<std::string>& triple);

} // namespace cx
