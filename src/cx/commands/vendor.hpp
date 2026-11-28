#pragma once

// `cx vendor` (roadmap 11): copies the sources of every locked registry and git
// dependency into a directory, so builds need no network and no cache.
//
//   vendor/
//   ├── config.toml               written by cx: the registries the packages came from
//   ├── index/<index path>        one [[version]] entry per vendored registry package
//   ├── <name>-<version>/         a registry package, unpacked
//   └── <name>-<commit12>/        a git package, its checked-out tree without .git
//
// Each package directory has a `.cx-checksum.toml` with the SHA-256 of every file,
// checked whenever the package is used, so local edits are detected.

#include "cx/resolve/resolver.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace cx::vendor {

inline constexpr std::string_view kChecksumFile = ".cx-checksum.toml";

/// Writes the vendor directory for a resolution. Fails if `dir` exists and was not
/// written by `cx vendor`. Returns the number of vendored packages.
Result<std::size_t> write(const Resolution& resolution, const std::filesystem::path& dir);

/// The directory of a vendored registry package.
std::filesystem::path registry_dir(const std::filesystem::path& vendor, std::string_view name,
                                   const std::string& version);

/// The directory of a vendored git package.
std::filesystem::path git_dir(const std::filesystem::path& vendor, std::string_view name, std::string_view commit);

/// Checks a vendored package against its .cx-checksum.toml: every listed file must be
/// unchanged, and there must be no other files.
Result<void> verify(const std::filesystem::path& package_dir);

/// The registry URLs recorded by `cx vendor` (registry name -> URL).
Result<std::map<std::string, std::string>> registry_urls(const std::filesystem::path& vendor);

} // namespace cx::vendor
