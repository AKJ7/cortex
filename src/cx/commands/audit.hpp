#pragma once

// `cx audit` (roadmap 10): checks cx.lock against an advisory database, a git
// repository (or directory) of TOML files, one advisory each:
//
//   [advisory]
//   id = "CX-2026-0001"
//   package = "mathx"
//   title = "Integer overflow in mathx::add"
//   url = "https://..."             # optional
//   informational = "unmaintained"  # optional: a warning instead of a vulnerability
//   withdrawn = "2026-03-01"        # optional: ignored
//
//   [versions]
//   affected = [">=1.0.0, <1.2.3"]  # requirements (Cargo syntax); any of them matches
//   patched = [">=1.2.3"]           # optional, shown in the report

#include "cx/resolve/lockfile.hpp"
#include "cx/resolve/version_set.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cx::audit {

struct Advisory {
    std::string id;
    std::string package;
    std::string title;
    std::optional<std::string> url;
    std::optional<std::string> informational;
    bool withdrawn = false;
    std::vector<std::string> affected_text;
    std::vector<VersionSet> affected;
    std::vector<std::string> patched;
    std::string file; // where it was read from
};

Result<Advisory> parse_advisory(std::string_view text, std::string_view source);

/// Every advisory in a database directory (all *.toml files, recursively).
Result<std::vector<Advisory>> load_database(const std::filesystem::path &dir);

/// Whether the advisory applies to `version`.
bool affects(const Advisory &advisory, const Version &version);

struct Finding {
    const LockedPackage *package;
    const Advisory *advisory;
    [[nodiscard]] bool is_warning() const {
        return advisory->informational.has_value();
    }
};

/// The advisories that apply to locked packages, sorted by package and id.
std::vector<Finding> check(const Lockfile &lock, const std::vector<Advisory> &advisories);

} // namespace cx::audit
