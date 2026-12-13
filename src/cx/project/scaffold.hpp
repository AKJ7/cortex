/**
 * @file scaffold.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The files `cx new` and `cx init` write, built in or from a template.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/project/template.hpp"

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
    /** `cx new --modules`: C++ modules and `import std;` instead of headers. */
    bool modules = false;
};

/// Creates a new package in `dir` (which may exist but must not contain cx.toml).
/// Existing files are never overwritten.
Result<void> scaffold(const std::filesystem::path& dir, const ScaffoldOptions& options);

/// `cx init --from`: writes `manifest` as `dir`'s cx.toml (refusing to replace one),
/// with `.gitignore` and `git init` as `scaffold` does, and no template sources.
Result<void> scaffold_manifest(const std::filesystem::path& dir, std::string_view manifest, bool init_git);

/**
 * @brief Writes a rendered template's files into `dir`.
 *
 * Like `scaffold`, it never overwrites a file, runs `git init` when asked (unless `dir` is
 * inside a work tree already) and makes sure `.gitignore` ignores `/target`.
 *
 * @param dir The new project's directory (created if missing)
 * @param files What `templates::render` produced; one of them must be `cx.toml`
 * @param init_git Whether to run `git init`
 * @return Nothing, or an error if a file exists already, there is no `cx.toml` or a write fails
 */
Result<void> scaffold_files(const std::filesystem::path& dir, const std::vector<templates::File>& files, bool init_git);

} // namespace cx
