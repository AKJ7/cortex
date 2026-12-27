/**
 * @file git.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Git dependencies: databases and checkouts in cx's cache, and small git queries.
 *
 * A repository's database and its checkouts share one lock (lock_file()), which resolve(),
 * checkout() and verify_commit() hold while they work on them, so concurrent cx processes
 * don't break each other's fetches.
 */
#pragma once

#include "cx/project/manifest.hpp"

#include <filesystem>
#include <string>

namespace cx::git {

/**
 * @brief The lock file of a cached repository's database and checkouts.
 *
 * @param cache cx's cache directory
 * @param repository The repository's directory name in `git/db/` and `git/checkouts/`
 * @return `<cache>/git/locks/<repository>.lock` (not next to the database, where it would be a cache entry)
 */
std::filesystem::path lock_file(const std::filesystem::path& cache, const std::string& repository);

/// Fetches the repository into cx's cache (if needed) and resolves the source's
/// tag/branch/rev to a full commit hash.
Result<std::string> resolve(const std::string& name, const GitSource& source);

/// Returns a checkout of `commit`, creating it in the cache if missing.
Result<std::filesystem::path> checkout(const std::string& name, const GitSource& source, const std::string& commit);

/// Fetches the repository again and checks that `commit` still exists in it, and that
/// a tag still points at it (for `cx verify`). Branches may move; that is not an error.
Result<void> verify_commit(const std::string& name, const GitSource& source, const std::string& commit);

/// Runs `git init` in `dir`. Returns false if git is unavailable or fails.
bool init_repository(const std::filesystem::path& dir);

/// Whether `dir` is inside an existing git work tree.
bool inside_work_tree(const std::filesystem::path& dir);

/// The author git would record (`git var GIT_AUTHOR_IDENT`: `GIT_AUTHOR_NAME` /
/// `GIT_AUTHOR_EMAIL`, else `user.name` / `user.email`), for `cx new`. Fails when git
/// is missing or knows no identity.
Result<Author> author();

} // namespace cx::git
