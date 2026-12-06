/**
 * @file patch.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Applying the root's `[patch.<name>] files` to a dependency's sources (roadmap 45).
 *
 * The pristine sources (an extracted, checksum-verified archive, a git checkout or a
 * vendored copy) stay as they are. The patched copy lives in
 * `<cache>/patched/<name>-<version>-<hash>/`, keyed by the source and the patches'
 * hashes, written once (atomically) and reused, and touched for `cx cache gc`.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cx::patch {

/**
 * @brief The hashes recorded in `cx.lock` for a package's patches.
 *
 * @param spec The `[patch.<name>]` declaration
 * @return "sha256:<hex>" of each file, in order, or an error naming a missing file
 */
Result<std::vector<std::string>> hashes(const PatchSpec& spec);

/** @brief One package to patch. */
struct Request {
    std::string name;
    std::string version;
    /** The pristine sources. */
    std::filesystem::path source;
    /** What identifies them: the archive checksum or the git commit. */
    std::string identity;
    /** The `[patch.<name>]` declaration of the root. */
    const PatchSpec& spec;
    /** The patches' hashes (see hashes()). */
    const std::vector<std::string>& hashes;
};

/**
 * @brief The patched copy of a package's sources, made if needed.
 *
 * A patch may not change `cx.toml`: dependencies are resolved before patches apply.
 *
 * @param request The package and its patches
 * @return The patched directory, or an error naming the patch file, the hunk and the
 *         line that don't apply
 */
Result<std::filesystem::path> apply(const Request& request);

} // namespace cx::patch
