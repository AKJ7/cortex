#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cx {

/// One resolved package in cx.lock.
struct LockedPackage {
    std::string name;
    std::string version; // empty only in migrated v1 lockfiles
    std::string source;  // "registry+<url>", "git+<url>?tag=...", or "path+<relative path>"
    std::optional<std::string> commit = std::nullopt;   // git
    std::optional<std::string> checksum = std::nullopt; // registry: "sha256:<hex>"
    std::vector<std::string> dependencies = {};         // names of the packages it depends on (sorted)

    bool operator==(const LockedPackage&) const = default;
};

struct Lockfile {
    static constexpr int kVersion = 2;

    std::vector<LockedPackage> packages;

    [[nodiscard]] const LockedPackage* find(std::string_view name, std::string_view source) const;
    [[nodiscard]] const LockedPackage* find(std::string_view name) const;

    bool operator==(const Lockfile&) const = default;
};

/// Loads cx.lock (version 1 or 2); returns an empty lockfile if it does not exist.
Result<Lockfile> load_lockfile(const std::filesystem::path& path);

/// Serializes a lockfile as version 2 (packages sorted by name).
std::string serialize_lockfile(const Lockfile& lockfile);

Result<void> save_lockfile(const std::filesystem::path& path, const Lockfile& lockfile);

} // namespace cx
