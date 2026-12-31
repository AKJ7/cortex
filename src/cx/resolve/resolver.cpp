/**
 * @file resolver.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Running the solver with locked versions preferred, and writing `cx.lock`.
 */
#include "cx/resolve/resolver.hpp"

#include "cx/registry/provider.hpp"
#include "cx/solver/pubgrub.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <string>

namespace cx {

const ResolvedPackage* Resolution::find(std::string_view name) const {
    auto it = std::ranges::find(packages, name, &ResolvedPackage::name);
    return it == packages.end() ? nullptr : &*it;
}

namespace {

/// Indents every non-empty line by two spaces.
std::string indent(std::string_view text) {
    std::string out;
    bool line_start = true;
    for (char c : text) {
        if (line_start && c != '\n') {
            out += "  ";
        }
        out += c;
        line_start = c == '\n';
    }
    return out;
}

std::string describe_locked(const LockedPackage& p) {
    if (p.commit) {
        return std::format("v{} ({})", p.version, p.commit->substr(0, 12));
    }
    return p.revision == 1 ? "v" + p.version : std::format("v{} (revision {})", p.version, p.revision);
}

/// Prints what changed between two lockfiles, Cargo-style.
void report_changes(const Lockfile& before, const Lockfile& after) {
    for (const auto& p : after.packages) {
        const auto* old = before.find(p.name);
        if (old == nullptr) {
            term::status("Locking", "{} {}", p.name, describe_locked(p));
        } else if (old->version != p.version || old->revision != p.revision || old->commit != p.commit ||
                   old->source != p.source) {
            term::status("Updating", "{} {} -> {}", p.name, describe_locked(*old), describe_locked(p));
        }
    }
    for (const auto& p : before.packages) {
        if (after.find(p.name) == nullptr) {
            term::status("Removing", "{} {}", p.name, describe_locked(p));
        }
    }
}

Result<Resolution> write_lockfile(const Manifest& root, const Lockfile& before, Resolution resolution,
                                  bool locked) {
    const auto path = root.lockfile_path();
    const auto text = serialize_lockfile(resolution.lockfile);
    const auto current = fs::exists(path) ? fs::read_file(path) : Result<std::string>{""};
    // Only line endings differing (CRLF from git's autocrlf) is no change: neither `--locked` nor rewriting the file.
    if (current && same_lockfile_text(*current, text)) {
        return resolution;
    }
    if (current && has_conflict_markers(*current) && locked) {
        return fail_kind(ErrorKind::Locked, "`{}` has merge conflicts; run `cx lock` to resolve them", path.string());
    }
    if (locked) {
        return fail_kind(ErrorKind::Locked, "`{}` needs to be updated but --locked was passed", path.string());
    }
    report_changes(before, resolution.lockfile);
    return fs::write_file(path, text).transform([&] { return std::move(resolution); });
}

/// The lockfile to start from: the one given (`cx lock` after a merge), else cx.lock.
Result<Lockfile> starting_lockfile(const Manifest& root, const ResolveOptions& options) {
    if (options.lockfile) {
        return *options.lockfile;
    }
    return load_lockfile(root.lockfile_path());
}

/** Says which packages `exclude-newer` couldn't judge, because their index entries have no date. */
void note_undated(const registry::Provider& provider) {
    const auto names = provider.undated();
    if (names.empty()) {
        return;
    }
    std::string list;
    for (const auto& name : names) {
        list += std::format("{}`{}`", list.empty() ? "" : ", ", name);
    }
    term::note(std::format("the registry doesn't say when some versions of {} were published, so `exclude-newer` "
                           "treats them as old enough",
                           list));
}

} // namespace

DateFilter DateFilter::of(const Manifest& root, const ResolveOptions& options) {
    return {.exclude_newer = options.exclude_newer ? options.exclude_newer : root.resolver.exclude_newer,
            .cooldown = options.cooldown ? options.cooldown : root.resolver.cooldown,
            .now = options.now.value_or(time::now())};
}

std::optional<std::string> DateFilter::excludes(std::optional<std::int64_t> published, bool exempt_cooldown) const {
    if (!published) {
        return std::nullopt;
    }
    if (exclude_newer && *published > exclude_newer->seconds) {
        return std::format("published {}, after `exclude-newer` {}", time::format_rfc3339(*published),
                           exclude_newer->text);
    }
    if (!exempt_cooldown && cooldown && cooldown->seconds > 0 && *published > now - cooldown->seconds) {
        return std::format("published {}, cooldown {}", time::format_rfc3339(*published), cooldown->text);
    }
    return std::nullopt;
}

Result<std::map<std::string, Version>> solve_versions(const Manifest& root, const ResolveOptions& options) {
    auto root_version = Version::parse(root.version);
    if (!root_version) {
        return forward_error(root_version);
    }
    return starting_lockfile(root, options).and_then([&](const Lockfile& lock) {
        registry::Provider provider{root, options.update ? Lockfile{} : lock, options, lock};
        return solver::solve(provider, *root_version)
            .and_then([&](const solver::SolveOutcome& outcome) -> Result<std::map<std::string, Version>> {
                if (const auto* failure = std::get_if<solver::NoSolution>(&outcome)) {
                    return fail_kind(ErrorKind::Resolution, "failed to resolve dependencies\n\n{}",
                                     indent(failure->report));
                }
                std::map<std::string, Version> out;
                for (const auto& [id, version] : std::get<solver::Solution>(outcome).versions) {
                    const auto name = provider.name(id);
                    // Feature packages ("fmt[color]") share their base package's version.
                    if (id != solver::kRoot && name.find('[') == std::string::npos) {
                        out.emplace(name, version);
                    }
                }
                return out;
            });
    });
}

Result<Resolution> resolve(const Manifest& root, const ResolveOptions& options) {
    auto root_version = Version::parse(root.version);
    if (!root_version) {
        return forward_error(root_version);
    }
    return starting_lockfile(root, options).and_then([&](const Lockfile& before) {
        // Locked versions are tried first, so a lockfile that still satisfies the
        // manifests resolves to itself without any backtracking.
        registry::Provider provider{root, options.update ? Lockfile{} : before, options, before};
        return solver::solve(provider, *root_version)
            .and_then([&](const solver::SolveOutcome& outcome) -> Result<Resolution> {
                if (const auto* failure = std::get_if<solver::NoSolution>(&outcome)) {
                    return fail_kind(ErrorKind::Resolution, "failed to resolve dependencies\n\n{}",
                                     indent(failure->report));
                }
                note_undated(provider);
                return provider.materialize(std::get<solver::Solution>(outcome));
            })
            .and_then([&](Resolution resolution) {
                return write_lockfile(root, before, std::move(resolution), options.locked);
            });
    });
}

} // namespace cx
