/**
 * @file git.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Git dependencies: shallow databases, checkouts per commit, and small git queries.
 */
#include "cx/fetch/git.hpp"

#include "cx/buildsys/cache.hpp"

#include "cx/fetch/http.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/lock.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace cx::git {
namespace {

using std::filesystem::path;

Result<void> require_git() {
    if (!process::find_program("git")) {
        return fail("`git` was not found in PATH; it is required for git dependencies");
    }
    return {};
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

std::string repo_key(const std::string& name, const GitSource& source) {
    return std::format("{}-{}", package_file_name(name), fs::hex(fs::fnv1a(source.url)).substr(0, 12));
}

Result<path> db_dir(const std::string& name, const GitSource& source) {
    return fs::cache_dir().transform([&](const path& cache) { return cache / "git" / "db" / repo_key(name, source); });
}

/// Runs git, discarding the output; a non-zero exit is an error.
Result<void> git(std::vector<std::string> args, bool quiet = false) {
    args.insert(args.begin(), "git");
    return process::run_checked(args, {.silence_stderr = quiet}).transform([](const process::Output&) {});
}

// Repositories already fetched during this cx invocation.
std::set<path>& fetched() {
    static std::set<path> set;
    return set;
}

/// Resolves a ref to a commit, or nullopt if the repository does not have it.
std::optional<std::string> rev_parse(const path& db, const std::string& ref) {
    auto result = process::run({"git", "-C", db.string(), "rev-parse", "--verify", "--quiet", ref + "^{commit}"},
                               {.capture_stdout = true, .silence_stderr = true});
    if (!result || !result->ok()) {
        return std::nullopt;
    }
    return trim(std::move(result->stdout_text));
}

std::string describe_ref(const GitSource& source) {
    if (source.tag) {
        return std::format("tag `{}`", *source.tag);
    }
    if (source.branch) {
        return std::format("branch `{}`", *source.branch);
    }
    if (source.rev) {
        return std::format("revision `{}`", *source.rev);
    }
    return "HEAD";
}

/// Where the database keeps the source's ref once fetched. Tags and branches keep their
/// names; the remote's HEAD and revs get refs of their own (a bare repository's HEAD is
/// a symbolic ref, and a rev may be a commit or any ref name).
std::string local_ref(const GitSource& source) {
    if (source.rev) {
        return "refs/cx/rev/" + fs::hex(fs::fnv1a(*source.rev));
    }
    if (source.tag || source.branch) {
        return source.ref();
    }
    return "refs/cx/HEAD";
}

/// The commit the database has for the source's ref.
std::optional<std::string> resolve_in(const path& db, const GitSource& source) {
    // A database cloned in full by an older cx, or after `full_fetch`, has refs under their own names.
    if (auto commit = rev_parse(db, local_ref(source))) {
        return commit;
    }
    return rev_parse(db, source.ref());
}

/// Keeps `commit` in the database for good: checkouts clone the database, which only
/// passes on commits that a ref reaches.
Result<void> pin(const path& db, const std::string& commit) {
    return git({"-C", db.string(), "update-ref", "refs/cx/commits/" + commit, commit});
}

/// Everything, as cx fetched before shallow fetches: for revs a shallow fetch can't name
/// (short hashes) and commits the server won't hand out on their own.
Result<void> full_fetch(const path& db, const GitSource& source) {
    std::vector<std::string> args{"-C", db.string(), "fetch", "--quiet", "--force", "--tags"};
    if (fs::exists(db / "shallow")) {
        args.emplace_back("--unshallow");
    }
    args.insert(args.end(), {source.url, "+refs/heads/*:refs/heads/*"});
    return git(std::move(args));
}

/// Fetches the source's ref, with `--depth 1` into a new or shallow database: a tag of a
/// large repository is a few MB instead of its whole history. A complete database (an
/// older cx's clone, or after `full_fetch`) stays complete.
Result<void> fetch_ref(const path& db, const std::string& name, const GitSource& source, bool fresh) {
    std::vector<std::string> args{"-C", db.string(), "fetch", "--quiet", "--force"};
    if (fresh || fs::exists(db / "shallow")) {
        args.emplace_back("--depth=1");
    }
    const auto remote = source.rev ? *source.rev : source.tag || source.branch ? source.ref() : std::string{"HEAD"};
    args.insert(args.end(), {source.url, std::format("+{}:{}", remote, local_ref(source))});
    if (source.rev) {
        // Only full hashes and ref names can be fetched by themselves; anything else needs everything.
        if (git(args, /*quiet=*/true)) {
            return {};
        }
        return full_fetch(db, source);
    }
    return git(std::move(args)).transform_error([&](const Error&) {
        return Error{std::format("could not fetch {} of `{}` from `{}`", describe_ref(source), name, source.url)};
    });
}

/// Touched when a ref was fetched, for the processes that waited meanwhile.
path fetch_stamp(const path& db, const GitSource& source) {
    return db / "cx-fetched" / fs::hex(fs::fnv1a(local_ref(source)));
}

/// The lock on a repository's database and checkouts, and since when this process wanted it.
struct RepoLock {
    FileLock lock;
    std::filesystem::file_time_type asked;

    /// Whether another process fetched the source's ref while this one waited for it.
    [[nodiscard]] bool fetched_meanwhile(const path& db, const GitSource& source) const {
        std::error_code ec;
        const auto when = std::filesystem::last_write_time(fetch_stamp(db, source), ec);
        return lock.waited() && !ec && when >= asked;
    }
};

Result<RepoLock> lock_repository(const std::string& name, const GitSource& source) {
    const auto asked = std::filesystem::file_time_type::clock::now();
    return fs::cache_dir()
        .and_then([&](const path& cache) {
            return FileLock::acquire(lock_file(cache, repo_key(name, source)),
                                     std::format("the git cache of `{}`", name));
        })
        .transform([&](FileLock lock) { return RepoLock{.lock = std::move(lock), .asked = asked}; });
}

/// Makes sure the database exists and has the source's ref, fetched once per run (or by the
/// process this one waited for).
Result<path> ensure_db(const std::string& name, const GitSource& source, const RepoLock& lock) {
    return require_git().and_then([&] { return db_dir(name, source); }).and_then([&](path db) -> Result<path> {
        if (fetched().contains(db)) {
            return db;
        }
        if (lock.fetched_meanwhile(db, source)) {
            fetched().insert(db);
            return db;
        }
        if (http::offline()) {
            if (fs::exists(db / "HEAD")) {
                return db; // use what an earlier run fetched
            }
            return fail_kind(ErrorKind::Network, "`{}` ({}) has never been fetched, and cx is in offline mode", name,
                             source.url);
        }
        Result<void> created;
        const bool fresh = !fs::exists(db / "HEAD");
        if (fresh) {
            term::status("Fetching", "{} ({})", name, source.url);
            created = fs::create_directories(db.parent_path())
                          .and_then([&] { return fs::remove_all(db); })
                          .and_then([&](std::uintmax_t) { return git({"init", "--quiet", "--bare", db.string()}); });
        } else {
            term::status("Updating", "{} ({})", name, source.url);
        }
        return created.and_then([&] { return fetch_ref(db, name, source, fresh); }).transform([&] {
            (void)fs::write_file(fetch_stamp(db, source), "");
            fetched().insert(db);
            return db;
        });
    });
}

/// Returns a database that contains `commit`: fetching the source's ref, then the commit
/// by itself, then everything, until it does.
Result<path> db_with_commit(const std::string& name, const GitSource& source, const std::string& commit,
                            const RepoLock& lock) {
    return db_dir(name, source).and_then([&](path db) -> Result<path> {
        if (fs::exists(db / "HEAD") && rev_parse(db, commit)) {
            return pin(db, commit).transform([&] { return db; }); // a database of an older cx has no pins
        }
        return ensure_db(name, source, lock).and_then([&](path fresh) -> Result<path> {
            if (!rev_parse(fresh, commit) && !http::offline()) {
                // A locked commit the ref has moved past (a branch), or a short rev.
                const bool alone = git({"-C", fresh.string(), "fetch", "--quiet", "--depth=1", source.url, commit},
                                       /*quiet=*/true)
                                       .has_value();
                if (!alone || !rev_parse(fresh, commit)) {
                    if (auto r = full_fetch(fresh, source); !r) {
                        return forward_error(r);
                    }
                }
            }
            if (!rev_parse(fresh, commit)) {
                return fail("commit {} of dependency `{}` no longer exists in `{}`; run `cx update`", commit, name,
                            source.url);
            }
            return pin(fresh, commit).transform([&] { return fresh; });
        });
    });
}

/// checkout() without a finished checkout, under the repository's lock.
Result<path> make_checkout(const std::string& name, const GitSource& source, const std::string& commit, const path& dir,
                           const RepoLock& lock) {
    return db_with_commit(name, source, commit, lock)
        .and_then([&](const path& db) {
            term::status("Checkout", "{} @ {}", name, commit.substr(0, 12));
            return fs::remove_all(dir)
                .and_then([&](std::uintmax_t) { return fs::create_directories(dir.parent_path()); })
                .and_then([&] { return git({"clone", "--quiet", "--no-checkout", db.string(), dir.string()}); })
                .and_then([&] {
                    // A clone takes branches and tags only. From a shallow database that can
                    // leave out a commit only cx's pin reaches (a locked commit the branch has
                    // moved past), so fetch the pin itself.
                    return git({"-C", dir.string(), "fetch", "--quiet", "--update-shallow", "origin",
                                std::format("+refs/cx/commits/{}:refs/cx/commit", commit)});
                });
        })
        .and_then(
            [&] { return git({"-C", dir.string(), "-c", "advice.detachedHead=false", "checkout", "--quiet", commit}); })
        .and_then([&]() -> Result<void> {
            if (!fs::exists(dir / ".gitmodules")) {
                return {};
            }
            // Point relative submodule URLs at the original remote, not the local db.
            return git({"-C", dir.string(), "remote", "set-url", "origin", source.url}).and_then([&] {
                return git({"-C", dir.string(), "submodule", "update", "--quiet", "--init", "--recursive"});
            });
        })
        .and_then([&] { return fs::write_file(dir / ".cx-ok", commit + "\n"); })
        .transform([&] { return dir; });
}

} // namespace

path lock_file(const path& cache, const std::string& repository) {
    return cache / "git" / "locks" / (repository + ".lock");
}

Result<std::string> resolve(const std::string& name, const GitSource& source) {
    auto lock = lock_repository(name, source);
    if (!lock) {
        return forward_error(lock);
    }
    // In the bare clone, HEAD points at the remote's default branch.
    return ensure_db(name, source, *lock).and_then([&](const path& db) -> Result<std::string> {
        auto commit = resolve_in(db, source);
        if (!commit) {
            return fail("could not find {} in `{}` for dependency `{}`", describe_ref(source), source.url, name);
        }
        return pin(db, *commit).transform([&] { return *commit; });
    });
}

Result<path> checkout(const std::string& name, const GitSource& source, const std::string& commit) {
    return fs::cache_dir().and_then([&](const path& cache) -> Result<path> {
        const auto dir = cache / "git" / "checkouts" / repo_key(name, source) / commit.substr(0, 12);
        const auto ok_marker = dir / ".cx-ok";
        cx::cache::touch(dir); // for `cx cache gc`
        cx::cache::touch(cache / "git" / "db" / repo_key(name, source));
        if (fs::exists(ok_marker)) {
            return dir;
        }
        return lock_repository(name, source).and_then([&](const RepoLock& lock) -> Result<path> {
            if (fs::exists(ok_marker)) {
                return dir; // made by the process this one waited for
            }
            return make_checkout(name, source, commit, dir, lock);
        });
    });
}

Result<void> verify_commit(const std::string& name, const GitSource& source, const std::string& commit) {
    auto lock = lock_repository(name, source);
    if (!lock) {
        return forward_error(lock);
    }
    // Fetched again (`cx verify` doesn't trust the cache), then the commit itself if the ref moved on.
    return ensure_db(name, source, *lock)
        .and_then([&](const path&) { return db_with_commit(name, source, commit, *lock); })
        .and_then([&](const path& db) -> Result<void> {
            if (source.tag) {
                const auto tagged = rev_parse(db, source.ref());
                if (!tagged) {
                    return fail("tag `{}` of `{}` no longer exists in `{}`", *source.tag, name, source.url);
                }
                if (*tagged != commit) {
                    return fail("tag `{}` of `{}` now points at {}, but cx.lock has {}: the tag was moved", *source.tag,
                                name, tagged->substr(0, 12), commit.substr(0, 12));
                }
            }
            return {};
        });
}

bool init_repository(const std::filesystem::path& dir) {
    if (!process::find_program("git")) {
        return false;
    }
    auto result = process::run({"git", "init", "--quiet", dir.string()}, {.silence_stderr = true});
    return result && result->ok();
}

Result<Author> author() {
    if (!process::find_program("git")) {
        return fail("`git` was not found in PATH");
    }
    // Without `user.useConfigOnly`, git guesses an identity from the login name and hostname when none is configured
    // (`runner@Mac-1234.local` on macOS), which would end up in `package.authors`. Only take what the user set:
    // `user.name`/`user.email` or `GIT_AUTHOR_NAME`/`GIT_AUTHOR_EMAIL`.
    return process::run({"git", "-c", "user.useConfigOnly=true", "var", "GIT_AUTHOR_IDENT"},
                        {.capture_stdout = true, .silence_stderr = true})
        .and_then([](const process::Output& out) -> Result<Author> {
            // "Ada Lovelace <ada@example.com> 1764300000 +0100": drop the timestamp.
            const auto& text = out.stdout_text;
            const auto close = text.rfind('>');
            if (!out.ok() || close == std::string::npos) {
                return fail("git knows no author; set one with `git config --global user.name \"Your Name\"` and "
                            "`git config --global user.email you@example.com`");
            }
            return parse_author(std::string_view{text}.substr(0, close + 1));
        });
}

bool inside_work_tree(const std::filesystem::path& dir) {
    if (!process::find_program("git")) {
        return false;
    }
    auto result = process::run({"git", "-C", dir.string(), "rev-parse", "--is-inside-work-tree"},
                               {.capture_stdout = true, .silence_stderr = true});
    return result && result->ok() && trim(result->stdout_text) == "true";
}

} // namespace cx::git
