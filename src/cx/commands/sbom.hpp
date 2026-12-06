/**
 * @file sbom.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx sbom` (roadmap 37): a software bill of materials from a `Resolution`.
 *
 * The SBOM lists what a build of the package uses: the `Resolution` after the feature
 * pass (so only the platform's dependencies), with the checksums and commits from
 * `cx.lock`. Output is deterministic: components are sorted, there is no timestamp
 * unless `SOURCE_DATE_EPOCH` gives one, and the serial number is derived from the
 * lockfile, so the same lockfile gives the same SBOM.
 */
#pragma once

#include "cx/resolve/resolver.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::sbom {

/** @brief The document formats `cx sbom` writes. */
enum class Format { CycloneDx, Spdx };

/**
 * @brief Parses a `--format` value.
 *
 * @param text "cyclonedx" or "spdx"
 * @return The format, or an error naming the valid values
 */
Result<Format> parse_format(std::string_view text);

/** @brief A vulnerability to list in a CycloneDX document (`--with-vulnerabilities`). */
struct Vulnerability {
    std::string id = {};
    std::string package = {};
    std::string title = {};
    std::optional<std::string> url = std::nullopt;
    /** The affected and patched ranges, as text for the description. */
    std::string affected = {};
    std::string patched = {};
};

/** @brief What goes into the document. */
struct Options {
    Format format = Format::CycloneDx;
    /** Also list dev- and build-dependencies, marked as such. */
    bool include_dev = false;
    /** `SOURCE_DATE_EPOCH`: the document's timestamp; nullopt: none (SPDX: 1970-01-01). */
    std::optional<std::int64_t> epoch = std::nullopt;
    /** The cx version written as the generating tool. */
    std::string tool_version = {};
    std::vector<Vulnerability> vulnerabilities = {};
};

/** @brief How a package is used by the root. */
enum class Scope { Normal, Dev, Build };

/** @brief One component of the SBOM: a package of the resolution. */
struct Component {
    std::string name;
    std::optional<std::string> version;
    /** The SPDX license expression; nullopt is NOASSERTION. */
    std::optional<std::string> license;
    std::string purl;
    /** "sha256" hex digest of a registry archive. */
    std::optional<std::string> sha256;
    std::optional<std::string> commit;
    /** The git repository of a git package. */
    std::optional<std::string> vcs_url;
    /** The cx.lock source id; empty for system and vcpkg packages. */
    std::string source;
    /** "registry", "git", "path", "system" or "vcpkg". */
    std::string origin;
    Scope scope = Scope::Normal;
    /** Found by find_package(): cx can't know which copy, so no version or hash. */
    bool from_environment = false;
    /** Direct dependencies listed in the document, sorted. */
    std::vector<std::string> dependencies;
};

/**
 * @brief The package URL of a package: `pkg:github/...` for GitHub sources, else `pkg:generic`.
 *
 * Registry packages carry `checksum` and `repository_url` qualifiers, git packages
 * `vcs_url`; `pkg:cx` is not a registered purl type yet.
 *
 * @param package The resolved package
 * @param locked Its cx.lock entry, if it has one
 * @return The purl
 */
std::string purl(const ResolvedPackage& package, const LockedPackage* locked);

/**
 * @brief The components of a resolution, sorted by name.
 *
 * @param res The resolution after the feature pass
 * @param include_dev Also the dev- and build-only packages
 * @return One component per package (the root is not one)
 */
std::vector<Component> components(const Resolution& res, bool include_dev);

/**
 * @brief The packages that would be NOASSERTION, with the fix for each, for warnings.
 *
 * @param list The components
 * @return One message per component without a license (system packages excepted)
 */
std::vector<std::string> license_warnings(const std::vector<Component>& list);

/**
 * @brief Writes the SBOM document.
 *
 * @param res The resolution after the feature pass
 * @param options The format and what to include
 * @return The JSON document with a final newline, or an error (vulnerabilities in SPDX)
 */
Result<std::string> generate(const Resolution& res, const Options& options);

} // namespace cx::sbom
