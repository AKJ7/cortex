#pragma once

// Discovering packages: `cx search`, `cx info` and `cx outdated`. The
// formatting is kept apart from the lookups so tests can check it without a registry.

#include "cx/formats/json.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/search.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::discover {

/// Opens the registry at `url`, with its configured name's token and signing keys.
Result<registry::Index> open_index(const std::string& url, const std::optional<std::string>& name);

/**
 * @brief `cx search` output: `name = "version"  # description` lines, ready for cx.toml, with the comments aligned.
 *
 * @param entries The matches, in the order to print them
 * @param registry The registry's name with `--registry`, written into every line; none for the default one
 * @return The lines
 */
std::string format_search(const std::vector<registry::SearchEntry>& entries,
                          const std::optional<std::string>& registry = std::nullopt);

/// The version `cx info NAME[@REQ]` shows: the exact version, else the newest matching
/// the requirement (or any, without one) that isn't yanked, preferring releases.
Result<const registry::IndexVersion*> pick_version(const std::string& name,
                                                   const std::vector<registry::IndexVersion>& versions,
                                                   const std::optional<std::string>& requirement);

/**
 * @brief `cx info`: one version of a package, and the list of all of them.
 *
 * @param name The package's name
 * @param versions Every version in the index
 * @param shown The version to describe
 * @param source_url Where its archive is
 * @param registry_url The registry's URL
 * @param registry The registry's name with `--registry`, for the line to add to cx.toml; none for the default one
 * @return The text to print
 */
std::string format_info(const std::string& name, const std::vector<registry::IndexVersion>& versions,
                        const registry::IndexVersion& shown, const std::string& source_url,
                        const std::string& registry_url, const std::optional<std::string>& registry = std::nullopt);
json::Value info_message(const std::string& name, const std::vector<registry::IndexVersion>& versions,
                         const registry::IndexVersion& shown, const std::string& source_url,
                         const std::string& registry_url);

/**
 * @brief The `Usage` section of a Markdown README: its text below a `## Usage` heading.
 *
 * The section ends at the next heading of the same level or higher. Headings inside fenced
 * code blocks don't count. Any heading level works (`# Usage` too); the name is matched
 * without case.
 *
 * @param markdown The README's text
 * @return The section with its heading, or nullopt when there is none
 */
std::optional<std::string> usage_section(std::string_view markdown);

/**
 * @brief A package's usage notes for coding agents, as `cx info --usage` prints them.
 *
 * `package.usage` names a file; without it, the `## Usage` section of the package's README
 * (`README.md`, `README`, any case) counts.
 *
 * @param dir The package's directory (an unpacked archive)
 * @param usage `package.usage` of its cx.toml, if it has one
 * @return The notes, nullopt when the package has none, or an error when `package.usage`
 *         names a file that isn't there
 */
Result<std::optional<std::string>> usage_notes(const std::filesystem::path& dir,
                                               const std::optional<std::string>& usage);

/// The newest version a cx.toml change could select: not yanked, and no pre-release
/// unless `prerelease` (a pre-release is already in use), as the solver would choose.
std::optional<Version> newest(const std::vector<registry::IndexVersion>& versions, bool prerelease);

struct OutdatedRow {
    std::string member; // the workspace member that declares it ("" outside a workspace)
    std::string name;
    std::string kind; // "normal", "build" or "dev"; "transitive" below the direct ones
    std::optional<std::string> locked;
    std::optional<std::string> compatible; // what `cx update` would pick
    std::optional<std::string> latest;     // the newest in the registry (may need a cx.toml change)
    /** The newest version `exclude-newer` or `cooldown` leaves out, when it is newer than the compatible one. */
    std::optional<std::string> held_back = std::nullopt;

    /// Whether `cx update` or a cx.toml change would give a newer version.
    [[nodiscard]] bool outdated() const {
        return locked != compatible || compatible != latest || held_back.has_value();
    }
};

/// The `cx outdated` table (a `Member` column only when one is set, `Held back` only when a row has one).
std::string format_outdated(const std::vector<OutdatedRow>& rows);
json::Value outdated_message(const OutdatedRow& row);

struct OutdatedOptions {
    /// 1: direct dependencies; more follows cx.lock's dependencies that far.
    unsigned depth = 1;
    ResolveOptions resolve = {};
};

/// The rows of every registry dependency of `packages` (the root package, or workspace
/// members), resolved through `root` (the package, or the workspace's synthetic root).
/// Never writes cx.lock and never fetches sources. Sorted by member, kind and name.
Result<std::vector<OutdatedRow>> outdated(const Manifest& root, const std::vector<const Manifest*>& packages,
                                          const OutdatedOptions& options);

} // namespace cx::discover
