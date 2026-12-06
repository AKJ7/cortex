/**
 * @file publish.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx package`, `cx publish`, `cx yank` and `cx owner` (roadmaps 02 and 42).
 *
 * A static registry (a directory, or a checkout of one) is published to by
 * appending the version's `[[version]]` block to the package's index file and
 * copying the archive next to it; index files only ever grow, except for the
 * `yanked` line of a version. An API registry (`api = "https://..."` in its
 * config.toml) takes the same block and archive over HTTP:
 *
 *   PUT <api>/v1/packages/<name>/<version>         body: u32 LE length, the block,
 *                                                  u32 LE length, the archive
 *   PUT <api>/v1/packages/<name>/<version>/yank    (and /unyank), empty body
 *
 * with `Authorization: Bearer <token>`.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/registry/index.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/// The files `cx package` puts in the archive, relative to the package root and
/// sorted: cx.toml, include/, src/, tests/, examples/, benches/, the files of
/// `[[bin]]`/`[[example]]`/`[[bench]]` paths, and top-level LICENSE*, README* and
/// COPYING*, adjusted by `package.include` and `package.exclude`. target/, .git/,
/// .cx/ and cx.lock are never included.
Result<std::vector<std::string>> package_files(const Manifest& manifest);

struct PackageArchive {
    std::filesystem::path path; // target/package/<name>-<version>.tar.gz
    std::string bytes;
    std::string checksum;       // "sha256:<hex>"
    std::size_t files = 0;
};

/// Builds the reproducible archive with a single top-level directory
/// `<name>-<version>/` and writes it to `<target_dir>/package/`. Dependencies declared
/// with `workspace = true` are written out in the archive's cx.toml, since the
/// workspace isn't part of the package.
Result<PackageArchive> build_archive(const Manifest& manifest, const std::filesystem::path& target_dir);

/// A dependency as the inline TOML value `cx add` would write for it.
Result<std::string> inline_dependency(const Dependency& dep);

/// What a registry requires that a local package doesn't: `description` and `license`.
Result<void> check_publishable(const Manifest& manifest);

/// The index entry for `manifest` in the registry at `index_url`. `registry_url_of`
/// maps a dependency's registry name (nullopt: the default) to its URL. Fails for
/// git and path dependencies and for dependencies on other registries.
Result<IndexVersion> make_index_entry(
    const Manifest& manifest, const std::string& checksum, const std::string& index_url,
    const std::function<Result<std::string>(const std::optional<std::string>&)>& registry_url_of);

/// Publishes into a local (static) index: copies the archive to where `dl` points and
/// appends the entry to the package's index file.
Result<void> publish_static(const Index& index, const std::string& name, const PackageArchive& archive,
                            const IndexVersion& entry);

/// Publishes through the registry's API.
Result<void> publish_api(const Index& index, const std::string& name, const PackageArchive& archive,
                         const IndexVersion& entry);

/// Rewrites the `yanked` line of one version in an index file (adding it if needed).
Result<std::string> set_yanked(std::string_view index_text, const Version& version, bool yanked);

/// Yanks or un-yanks a version: in place for a local index, through the API otherwise.
Result<void> yank(const Index& index, const std::string& name, const Version& version, bool yanked);

/**
 * @brief The owners of a package on a `cx-registry` server (roadmap 42).
 *
 * @param index The registry; it needs an `api`
 * @param name The package
 * @return Its owners (users and `team:<name>`), or an error for a static registry or a
 *         package the registry doesn't have
 */
Result<std::vector<std::string>> list_owners(const Index& index, const std::string& name);

/**
 * @brief Adds or removes owners of a package on a `cx-registry` server.
 *
 * @param index The registry; it needs an `api`
 * @param name The package
 * @param owners Users and `team:<name>`
 * @param add Add them (else remove them)
 * @return Nothing, or the server's refusal
 */
Result<void> change_owners(const Index& index, const std::string& name, const std::vector<std::string>& owners,
                           bool add);

} // namespace cx::registry
