/**
 * @file publish.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx package`, `cx publish`, `cx yank` and `cx owner`.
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
#include "cx/registry/storage.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::registry {

/// The files `cx package` puts in the archive, relative to the package root and
/// sorted: cx.toml, include/, src/, tests/, examples/, benches/, the files of
/// `[[bin]]`/`[[example]]`/`[[bench]]` paths, and top-level LICENSE*, README* and
/// COPYING*, adjusted by `package.include` and `package.exclude`. target/, .git/,
/// .cx/ and cx.lock are never included.
Result<std::vector<std::string>> package_files(const Manifest& manifest);

/** @brief A prebuilt binary archive published with a version (`cx publish --binaries`). */
struct BinaryArchive {
    /** Its path in the index, the entry's relative `url`: `binaries/<name>/<version>/<file>`. */
    std::string path;
    std::string bytes;
};

struct PackageArchive {
    std::filesystem::path path; // target/package/<name>-<version>.tar.gz
    std::string bytes;
    std::string checksum;       // "sha256:<hex>"
    std::size_t files = 0;
    /** Prebuilt binaries uploaded with it, listed in the entry's `[[version.binary]]`. */
    std::vector<BinaryArchive> binaries = {};
};

/**
 * @brief The binaries `cx dist` wrote, as index entries and the archives to upload.
 *
 * @param dir `cx dist`'s output directory, with its manifest
 * @param name The package
 * @param version Its version, which the manifest must have
 * @param bins The package's programs
 * @param manifest_name The manifest's file name (`[dist] manifest`)
 * @return One entry (with a relative `url`) and one archive per platform, or an error for another version,
 *         a missing archive or a checksum that doesn't match
 */
Result<std::pair<std::vector<IndexBinary>, std::vector<BinaryArchive>>>
dist_binaries(const std::filesystem::path& dir, std::string_view name, std::string_view version,
              const std::vector<std::string>& bins, std::string_view manifest_name = "dist-manifest.toml");

/**
 * @brief Checks that a binary entry points at an archive the registry stores itself.
 *
 * @param binary The entry
 * @param name The package
 * @param version Its version
 * @return Nothing, or an error unless `url` is `binaries/<name>/<version>/<file>`
 */
Result<void> check_binary_url(const IndexBinary& binary, std::string_view name, std::string_view version);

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

/**
 * @brief The order to publish packages in: each one after the packages of the list it depends on.
 *
 * Normal and build-dependencies count, on any platform; dev-dependencies aren't part of a published
 * package. Packages that don't depend on each other are in the list's order.
 *
 * @param packages The packages, such as a workspace's members
 * @return Indexes into `packages`, or an error that shows a dependency cycle
 */
Result<std::vector<std::size_t>> publish_order(std::span<const Manifest> packages);

/**
 * @brief Whether the registry has a version already, so that it can't be published (again).
 *
 * @param versions The package's versions in the registry
 * @param version The version as cx.toml writes it
 * @return True when it's there, yanked or not
 */
bool has_version(const std::vector<IndexVersion>& versions, std::string_view version);

/**
 * @brief Checks that a member's dependencies on other members can be met from the registry.
 *
 * A dependency on a member must be a version requirement, and that version must be in the registry already or
 * be published before it.
 *
 * @param package The member to publish
 * @param members Every member of the workspace
 * @param publishing The names of the members published in the same run
 * @param published The versions of a package the registry has
 * @return Nothing, or an error that says what to change or to publish too
 */
Result<void>
check_member_dependencies(const Manifest& package, std::span<const Manifest> members,
                          const std::vector<std::string>& publishing,
                          const std::function<Result<std::vector<Version>>(const std::string&)>& published);

/// Publishes into a local (static) index: copies the archive to where `dl` points (and the
/// binaries to their paths), then appends the entry to the package's index file.
Result<void> publish_static(const Index& index, const std::string& name, const PackageArchive& archive,
                            const IndexVersion& entry);

/**
 * @brief The same, into any storage of the index's files (`cx-registry`).
 *
 * @param index The index, for its `dl` template
 * @param storage The index's files
 * @param name The package
 * @param archive The archive and prebuilt binaries
 * @param entry The version's index entry
 * @return Nothing, or an error if the version's archive exists or a file can't be written
 */
Result<void> publish_static(const Index& index, Storage& storage, const std::string& name,
                            const PackageArchive& archive, const IndexVersion& entry);

/**
 * @brief Where an index keeps a version's archive.
 *
 * @param index The index
 * @param name The package
 * @param version The version (its own `url` wins over the `dl` template)
 * @return The archive's key in the index's storage, or an error if it is on another server
 */
Result<std::string> archive_key(const Index& index, const std::string& name, const IndexVersion& version);

/**
 * @brief The body of an upload to `PUT <api>/v1/packages/<name>/<version>`.
 *
 * Each part follows its length (u32, little-endian): the index entry, the archive, then each binary's path
 * and bytes.
 *
 * @param entry_text The serialized index entry
 * @param archive The archive and its binaries
 * @return The body
 */
std::string upload_body(std::string_view entry_text, const PackageArchive& archive);

/**
 * @brief Publishes through the registry's API (the binaries follow the archive in the upload).
 *
 * @param index The registry
 * @param name The package
 * @param archive Its archive and binaries
 * @param entry The index entry
 * @param token A token to use instead of the registry's credential providers (from trusted publishing)
 * @return Nothing, or the registry's refusal
 */
Result<void> publish_api(const Index& index, const std::string& name, const PackageArchive& archive,
                         const IndexVersion& entry, const std::optional<std::string>& token = std::nullopt);

/// Rewrites the `yanked` line of one version in an index file, in all its revisions (adding it if needed).
Result<std::string> set_yanked(std::string_view index_text, const Version& version, bool yanked);

/// Yanks or un-yanks a version: in place for a local index, through the API otherwise.
Result<void> yank(const Index& index, const std::string& name, const Version& version, bool yanked);

/**
 * @brief The owners of a package on a `cx-registry` server.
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
