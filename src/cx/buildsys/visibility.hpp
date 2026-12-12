#pragma once

// Public and private dependencies (roadmap 17). A library's dependency is public
// when `public = true`, private with `public = false`, and otherwise public only if
// the package's own public headers (`include/`) include one of its headers, so
// packages written before `public` existed keep working.

#include "cx/support/error.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cx {
struct ResolvedPackage;
} // namespace cx

namespace cx::visibility {

/// One `#include` in a public header.
struct Include {
    std::string header; // the including file, relative to the include directory, with `/`
    std::string path;   // what it includes: "fmt/core.h"
};

/// The `#include <...>` and `#include "..."` lines of every file below `include_dir`,
/// sorted by header. A missing directory has none.
Result<std::vector<Include>> public_includes(const std::filesystem::path& include_dir);

/// The paths `#include` lines in `text` name, in order.
std::vector<std::string> includes_in(std::string_view text);

/// What cx knows about a dependency to tell whether an include path is one of its headers.
struct DependencyHeaders {
    std::string name;                                // "fmt"
    std::vector<std::filesystem::path> include_dirs; // its public include directories, if known
    std::vector<std::string> aliases = {};           // other names its headers use (a find_package name)
};

/// Whether `include` (e.g. "fmt/core.h") is a header of the dependency: it exists in one
/// of its include directories, or its first component (or, for a top-level header, its
/// stem) is the dependency's name, identifier or an alias, ignoring case.
[[nodiscard]] bool belongs_to(std::string_view include, const DependencyHeaders& dep);

/**
 * @brief What cx knows about a resolved dependency's headers: its include directories, or for
 *        system and vcpkg packages only the names their headers use.
 *
 * @param dep The resolved dependency
 * @return Its headers, as `belongs_to` reads them
 */
DependencyHeaders headers_of(const ResolvedPackage& dep);

/**
 * @brief Whether one of a dependency's include directories holds a file, so that "none of its
 *        headers is included" can be decided (roadmap 67).
 *
 * @param headers The dependency's headers
 * @return Whether there is a header to look for
 */
[[nodiscard]] bool has_known_headers(const DependencyHeaders& headers);

} // namespace cx::visibility
