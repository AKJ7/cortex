#pragma once

#include "cx/project/manifest.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace cx {

struct ScaffoldOptions {
    std::string name;
    bool library = false;
    Language language = Language::Cxx;
    std::optional<int> standard;
    bool init_git = true;
    /// Written to `package.authors` (`cx new --author-from`).
    std::optional<Author> author = std::nullopt;
};

/// Creates a new package in `dir` (which may exist but must not contain cx.toml).
/// Existing files are never overwritten.
Result<void> scaffold(const std::filesystem::path& dir, const ScaffoldOptions& options);

/// `cx init --from`: writes `manifest` as `dir`'s cx.toml (refusing to replace one),
/// with `.gitignore` and `git init` as `scaffold` does, and no template sources.
Result<void> scaffold_manifest(const std::filesystem::path& dir, std::string_view manifest, bool init_git);

} // namespace cx
