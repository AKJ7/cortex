/**
 * @file cache.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx cache`: scanning `<cache>`, recording last uses, and selecting entries to remove.
 */
#include "cx/buildsys/cache.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/git.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/lock.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cx::cache {
namespace {

using std::filesystem::path;

constexpr std::int64_t kDay = 24 * 60 * 60;
constexpr std::int64_t kDefaultAge = 90 * kDay;
constexpr std::string_view kLastUse = "last-use.toml";

std::set<path>& touched() {
    static std::set<path> set;
    return set;
}

std::int64_t seconds(std::filesystem::file_time_type t) { return fs::unix_seconds(t); }

std::int64_t mtime(const path& p) {
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(p, ec);
    return ec ? 0 : seconds(t);
}

/// Total size of the files below `p`, and the newest modification time among them.
std::pair<std::uintmax_t, std::int64_t> usage(const path& p) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(p, ec)) {
        const auto size = std::filesystem::file_size(p, ec);
        return {ec ? 0 : size, mtime(p)};
    }
    std::uintmax_t total = 0;
    std::int64_t newest = mtime(p);
    std::filesystem::recursive_directory_iterator it{p, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        std::error_code e;
        if (it->is_regular_file(e) && !e) {
            const auto size = it->file_size(e);
            total += e ? 0 : size;
            newest = std::max(newest, mtime(it->path()));
        }
    }
    return {total, newest};
}

std::vector<path> children(const path& dir) {
    std::vector<path> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it{dir, ec}; !ec && it != std::filesystem::directory_iterator{};
         it.increment(ec)) {
        out.push_back(it->path());
    }
    std::ranges::sort(out);
    return out;
}

Result<std::map<std::string, std::int64_t, std::less<>>> read_last_use(const path& cache) {
    std::map<std::string, std::int64_t, std::less<>> out;
    const auto file = cache / kLastUse;
    if (!fs::exists(file)) {
        return out;
    }
    return toml::parse_file(file).transform([&](const toml::Table& doc) {
        if (const auto* used = toml::find(doc, "used"); used != nullptr && used->is_table()) {
            for (const auto& [key, value] : used->as_table()) {
                if (value.is_integer()) {
                    out.emplace(key, value.as_integer());
                }
            }
        }
        return out;
    });
}

std::string relative_key(const path& cache, const path& entry) {
    return entry.lexically_relative(cache).generic_string();
}

/// "git+https://x/y?tag=v1" -> "https://x/y".
std::string git_url(std::string_view source) {
    source.remove_prefix(4);
    return std::string{source.substr(0, source.find('?'))};
}

/// The current project's lockfile, if the current directory is in one.
Keep keep_for_current_project() {
    auto cwd = fs::current_path();
    if (!cwd) {
        return {};
    }
    auto root = find_workspace_root(*cwd);
    if (!root) {
        root = find_project_root(*cwd);
    }
    if (!root) {
        return {};
    }
    auto lock = load_lockfile(*root / kLockfileName);
    return lock ? keep_for(*lock) : Keep{};
}

/// The lock of an entry other cx processes may be writing: git databases and checkouts, and
/// unpacked registry packages.
std::optional<path> lock_of(const Entry& entry) {
    // "git/db/<repo>", "git/checkouts/<repo>/<commit>", "registry/<index>/src/<name>-<version>"
    std::vector<std::string> parts;
    auto cache = entry.path;
    for (const auto& part : path{entry.key}) {
        parts.push_back(part.string());
        cache = cache.parent_path();
    }
    if (entry.kind == Kind::Git && parts.size() >= 3) {
        return git::lock_file(cache, parts[2]);
    }
    if (entry.kind == Kind::Registry && parts.size() == 4 && parts[2] == "src") {
        return registry_lock_file(entry.path);
    }
    return std::nullopt;
}

Result<std::uintmax_t> remove(const std::vector<const Entry*>& entries) {
    std::uintmax_t freed = 0;
    for (const auto* e : entries) {
        // Not under a cx that is fetching into it or checking it out.
        std::optional<FileLock> lock;
        if (const auto file = lock_of(*e)) {
            auto acquired = FileLock::acquire(*file, std::format("the cache entry `{}`", e->key));
            if (!acquired) {
                return forward_error(acquired);
            }
            lock = std::move(*acquired);
        }
        auto removed = fs::remove_all(e->path);
        if (!removed) {
            return forward_error(removed);
        }
        freed += e->size;
        if (e->kind == Kind::Git) {
            // git/checkouts/<repo>/ once its last commit is gone (remove() only removes empty directories).
            std::error_code ec;
            std::filesystem::remove(e->path.parent_path(), ec);
        }
    }
    return freed;
}

} // namespace

std::string_view to_string(Kind kind) {
    switch (kind) {
    case Kind::Registry: return "registry";
    case Kind::Index: return "index";
    case Kind::Git: return "git";
    case Kind::Artifacts: return "artifacts";
    case Kind::Tools: return "tools";
    case Kind::Toolchains: return "toolchains";
    case Kind::Install: return "install";
    case Kind::Scripts: return "scripts";
    case Kind::Patched: return "patched";
    case Kind::Conan: return "conan";
    case Kind::StdModules: return "std-modules";
    case Kind::Runs: return "runs";
    case Kind::IndexChecks: return "index-checks";
    }
    return "registry";
}

std::vector<Kind> all_kinds() {
    return {Kind::Registry, Kind::Index,   Kind::Git,     Kind::Artifacts, Kind::Tools,      Kind::Toolchains,
            Kind::Install,  Kind::Scripts, Kind::Patched, Kind::Conan,     Kind::StdModules, Kind::Runs,
            Kind::IndexChecks};
}

Result<Kind> parse_kind(std::string_view text) {
    for (auto kind : all_kinds()) {
        if (to_string(kind) == text) {
            return kind;
        }
    }
    return fail("unknown cache kind `{}` (expected registry, index, git, artifacts, tools, toolchains, install, "
                "scripts, patched, conan, std-modules, runs or index-checks)",
                text);
}

path registry_lock_file(const path& unpacked) {
    return unpacked.parent_path().parent_path() / "locks" / (unpacked.filename().string() + ".lock");
}

void touch(const path& entry) { touched().insert(entry); }

Result<void> flush() {
    if (touched().empty()) {
        return {};
    }
    return fs::cache_dir().and_then([](const path& cache) -> Result<void> {
        auto known = read_last_use(cache);
        if (!known) {
            known = std::map<std::string, std::int64_t, std::less<>>{}; // a damaged file is replaced
        }
        const auto t = now();
        for (const auto& entry : touched()) {
            const auto key = relative_key(cache, entry);
            if (!key.empty() && !key.starts_with("..")) {
                (*known)[key] = t;
            }
        }
        touched().clear();
        std::string text = "# When cx last used each cache entry (seconds since 1970), for `cx cache gc`.\n[used]\n";
        for (const auto& [key, value] : *known) {
            if (fs::exists(cache / key)) {
                text += std::format("{} = {}\n", toml::quote(key), value);
            }
        }
        return fs::write_file(cache / kLastUse, text);
    });
}

Result<std::vector<Entry>> scan(const path& cache, const std::set<std::string>& pinned_tools) {
    auto last_use = read_last_use(cache);
    if (!last_use) {
        last_use = std::map<std::string, std::int64_t, std::less<>>{};
    }
    std::vector<Entry> out;
    const auto add = [&](Kind kind, const path& p, std::optional<std::int64_t> used = std::nullopt) {
        const auto [size, newest] = usage(p);
        Entry e{.kind = kind, .path = p, .key = relative_key(cache, p), .size = size, .last_use = used.value_or(newest)};
        if (auto it = last_use->find(e.key); it != last_use->end()) {
            e.last_use = std::max(e.last_use, it->second);
        }
        out.push_back(std::move(e));
    };
    for (const auto& index : children(cache / "registry")) {
        for (const auto& p : children(index / "src")) {
            add(Kind::Registry, p);
        }
        for (const auto& p : children(index / "archives")) {
            add(Kind::Registry, p);
        }
        if (fs::is_directory(index / "index")) {
            add(Kind::Index, index / "index");
        }
    }
    for (const auto& p : children(cache / "git" / "db")) {
        add(Kind::Git, p);
    }
    for (const auto& repo : children(cache / "git" / "checkouts")) {
        for (const auto& p : children(repo)) {
            add(Kind::Git, p);
        }
    }
    for (const auto& p : children(cache / "artifacts")) {
        if (!fs::is_directory(p)) {
            continue;
        }
        // CMake touches cx-artifact.used whenever it imports the artifact.
        const auto used = fs::exists(p / "cx-artifact.used") ? mtime(p / "cx-artifact.used") : mtime(p);
        add(Kind::Artifacts, p, used);
    }
    for (const auto& p : children(cache / "tools")) {
        if (!fs::is_directory(p)) {
            continue;
        }
        add(Kind::Tools, p);
        out.back().superseded = !pinned_tools.contains(p.filename().string());
    }
    for (const auto& p : children(cache / "toolchains")) {
        add(Kind::Toolchains, p);
        // A dot entry is an install in progress, or one that was interrupted: a day later, the latter.
        out.back().superseded = p.filename().string().starts_with('.') && mtime(p) < now() - 24 * 60 * 60;
    }
    for (const auto& p : children(cache / "install")) {
        add(Kind::Install, p);
    }
    // Builds of single-file programs, one per script.
    for (const auto& p : children(cache / "scripts")) {
        add(Kind::Scripts, p);
    }
    // Dependencies with [patch] files applied, one per source and set of patches.
    for (const auto& p : children(cache / "patched")) {
        add(Kind::Patched, p);
    }
    // `import std`: the standard library module, one per compiler, standard and flags.
    for (const auto& p : children(cache / "std-modules")) {
        if (!p.filename().string().starts_with('.')) {
            add(Kind::StdModules, p);
        }
    }
    // `cx x`: one build (or prebuilt binary) per package, version and settings.
    for (const auto& p : children(cache / "runs")) {
        add(Kind::Runs, p);
    }
    // `cx index check`: one small file per version that passed.
    for (const auto& p : children(cache / "index-checks")) {
        add(Kind::IndexChecks, p);
    }
    // Conan's home, one entry: Conan manages what's inside.
    if (fs::is_directory(cache / "conan")) {
        add(Kind::Conan, cache / "conan");
    }
    std::ranges::sort(out, {}, &Entry::key);
    return out;
}

Keep keep_for(const Lockfile& lock) {
    Keep keep;
    for (const auto& p : lock.packages) {
        if (p.source.starts_with("registry+")) {
            keep.registry.insert(std::format("{}-{}", package_file_name(p.name), p.version));
        }
        if (!p.patches.empty()) {
            keep.patched.insert(std::format("{}-{}", package_file_name(p.name), p.version));
        }
        if (p.source.starts_with("git+")) {
            const auto repo =
                std::format("{}-{}", package_file_name(p.name), fs::hex(fs::fnv1a(git_url(p.source))).substr(0, 12));
            keep.git.insert("db/" + repo);
            if (p.commit) {
                keep.git.insert(std::format("checkouts/{}/{}", repo, p.commit->substr(0, 12)));
            }
        }
    }
    return keep;
}

std::vector<const Entry*> select(const std::vector<Entry>& entries, const GcOptions& options, const Keep& keep) {
    auto kinds = options.kinds;
    if (kinds.empty()) {
        kinds = {Kind::Registry, Kind::Git,     Kind::Artifacts, Kind::Tools,      Kind::Toolchains,
                 Kind::Install,  Kind::Scripts, Kind::Patched,   Kind::StdModules, Kind::Runs,
                 Kind::IndexChecks};
    }
    const auto kept = [&](const Entry& e) {
        if (e.kind == Kind::Registry) {
            auto name = e.path.filename().string();
            if (name.ends_with(".tar.gz")) {
                name.resize(name.size() - 7);
            } else if (name.ends_with(".overlay")) {
                name.resize(name.size() - 8); // a seed index's overlay files
            }
            return keep.registry.contains(name);
        }
        if (e.kind == Kind::Git) {
            const auto key = e.key.substr(e.key.find('/') + 1); // without "git/"
            return keep.git.contains(key);
        }
        if (e.kind == Kind::Patched) {
            // "<name>-<version>-<hash>": the hash says which patches, the lockfile only which package.
            const auto name = e.path.filename().string();
            const auto dash = name.rfind('-');
            return dash != std::string::npos && keep.patched.contains(name.substr(0, dash));
        }
        return false;
    };
    const auto max_age = options.max_age ? options.max_age : (options.max_size ? std::nullopt : std::optional{kDefaultAge});
    std::vector<const Entry*> candidates;
    for (const auto& e : entries) {
        if (std::ranges::contains(kinds, e.kind) && !kept(e)) {
            candidates.push_back(&e);
        }
    }
    std::vector<const Entry*> out;
    std::vector<const Entry*> rest;
    for (const auto* e : candidates) {
        if (e->superseded || (max_age && e->last_use <= options.now - *max_age)) {
            out.push_back(e);
        } else {
            rest.push_back(e);
        }
    }
    if (options.max_size) {
        std::uintmax_t total = 0;
        for (const auto& e : entries) {
            if (std::ranges::contains(kinds, e.kind)) {
                total += e.size;
            }
        }
        for (const auto* e : out) {
            total -= std::min(total, e->size);
        }
        // Least recently used first; the key breaks ties, so the choice is deterministic.
        std::ranges::sort(rest, [](const Entry* a, const Entry* b) {
            return a->last_use != b->last_use ? a->last_use < b->last_use : a->key < b->key;
        });
        for (const auto* e : rest) {
            if (total <= *options.max_size) {
                break;
            }
            out.push_back(e);
            total -= std::min(total, e->size);
        }
    }
    std::ranges::sort(out, {}, &Entry::key);
    return out;
}

Result<std::int64_t> parse_age(std::string_view text) {
    std::int64_t n = 0;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    const std::string_view unit{ptr, static_cast<std::size_t>(text.data() + text.size() - ptr)};
    std::int64_t scale = 0;
    if (unit == "s") {
        scale = 1;
    } else if (unit == "m") {
        scale = 60;
    } else if (unit == "h") {
        scale = 60 * 60;
    } else if (unit == "d") {
        scale = kDay;
    } else if (unit == "w") {
        scale = 7 * kDay;
    }
    if (ec != std::errc{} || n < 0 || scale == 0) {
        return fail("invalid age `{}`: use a number and s, m, h, d or w, e.g. `90d`", text);
    }
    return n * scale;
}

Result<std::uintmax_t> parse_size(std::string_view text) {
    std::uintmax_t n = 0;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    std::string unit{ptr, static_cast<std::size_t>(text.data() + text.size() - ptr)};
    std::ranges::transform(unit, unit.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::map<std::string, std::uintmax_t> units{{"", 1},           {"b", 1},
                                                      {"k", 1ULL << 10}, {"kb", 1000},   {"kib", 1ULL << 10},
                                                      {"m", 1ULL << 20}, {"mb", 1000000}, {"mib", 1ULL << 20},
                                                      {"g", 1ULL << 30}, {"gb", 1000000000}, {"gib", 1ULL << 30}};
    const auto it = units.find(unit);
    if (ec != std::errc{} || it == units.end()) {
        return fail("invalid size `{}`: use a number and B, KiB, MiB or GiB (or KB, MB, GB), e.g. `10GiB`", text);
    }
    return n > UINTMAX_MAX / it->second ? UINTMAX_MAX : n * it->second;
}

std::string format_size(std::uintmax_t bytes) {
    constexpr std::array<std::string_view, 4> kUnits{"B", "KiB", "MiB", "GiB"};
    auto value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024 && unit + 1 < kUnits.size()) {
        value /= 1024;
        ++unit;
    }
    return unit == 0 ? std::format("{} B", bytes) : std::format("{:.1f} {}", value, kUnits[unit]);
}

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::optional<std::string> auto_gc_setting() {
    if (const char* env = std::getenv("CX_CACHE_AUTO_GC"); env != nullptr && *env != '\0') {
        return std::string{env};
    }
    if (const auto* entry = config::current().find("cache.auto-gc")) {
        return entry->value.as_string();
    }
    return std::nullopt;
}

void auto_gc() {
    const auto setting = auto_gc_setting();
    if (!setting || *setting == "off" || http::offline()) {
        return;
    }
    auto age = parse_age(*setting);
    auto cache = fs::cache_dir();
    if (!age || !cache || !fs::is_directory(*cache)) {
        return;
    }
    const auto stamp = *cache / ".last-gc";
    if (fs::exists(stamp) && mtime(stamp) > now() - kDay) {
        return;
    }
    auto entries = scan(*cache, provision::pinned_tool_dirs());
    if (!entries) {
        return;
    }
    const auto chosen = select(*entries, {.max_age = *age, .now = now()}, keep_for_current_project());
    if (auto freed = remove(chosen); freed && !chosen.empty()) {
        term::status("Removed", "{} unused cache entries ({}), as `cache.auto-gc` asks", chosen.size(),
                     format_size(*freed));
    }
    (void)fs::write_file(stamp, std::to_string(now()) + "\n");
}

Result<std::uintmax_t> remove_entries(const std::vector<const Entry*>& entries) { return remove(entries); }

Keep current_project_keep() { return keep_for_current_project(); }

} // namespace cx::cache
