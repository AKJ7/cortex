/**
 * @file lockfile.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading and writing `cx.lock`.
 */
#include "cx/resolve/lockfile.hpp"

#include "cx/formats/toml.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <set>
#include <tuple>

namespace cx {

const LockedPackage* Lockfile::find(std::string_view name, std::string_view source) const {
    auto it = std::ranges::find_if(packages,
                                   [&](const LockedPackage& p) { return p.name == name && p.source == source; });
    return it == packages.end() ? nullptr : &*it;
}

const LockedPackage* Lockfile::find(std::string_view name) const {
    auto it = std::ranges::find(packages, name, &LockedPackage::name);
    return it == packages.end() ? nullptr : &*it;
}

namespace {

std::optional<std::string> optional_string(const toml::Value& entry, std::string_view key) {
    const auto* v = entry.find(key);
    return v != nullptr && v->is_string() ? std::optional{v->as_string()} : std::nullopt;
}

Result<LockedPackage> parse_entry(const toml::Value& entry, std::int64_t version) {
    auto name = optional_string(entry, "name");
    auto source = optional_string(entry, "source");
    if (!name || !source) {
        return fail("each [[package]] needs `name` and `source`");
    }
    LockedPackage package{.name = std::move(*name),
                          .version = optional_string(entry, "version").value_or(""),
                          .source = std::move(*source),
                          .commit = optional_string(entry, "commit"),
                          .checksum = optional_string(entry, "checksum"),
                          .dependencies = {},
                          .patches = {}};
    if (version >= 2 && package.version.empty()) {
        return fail("[[package]] `{}` has no `version`", package.name);
    }
    if (const auto* revision = entry.find("revision"); revision != nullptr) {
        constexpr std::int64_t kMost = 1'000'000;
        if (!revision->is_integer() || revision->as_integer() < 1 || revision->as_integer() > kMost) {
            return fail("`revision` of `{}` must be a whole number from 1", package.name);
        }
        package.revision = static_cast<int>(revision->as_integer());
    }
    if (const auto* deps = entry.find("dependencies"); deps != nullptr) {
        if (!deps->is_array()) {
            return fail("`dependencies` of `{}` must be an array", package.name);
        }
        for (const auto& dep : deps->as_array()) {
            if (!dep.is_string()) {
                return fail("`dependencies` of `{}` must be an array of strings", package.name);
            }
            package.dependencies.push_back(dep.as_string());
        }
    }
    if (const auto* patches = entry.find("patches"); patches != nullptr) {
        if (!patches->is_array()) {
            return fail("`patches` of `{}` must be an array", package.name);
        }
        for (const auto& patch : patches->as_array()) {
            if (!patch.is_string()) {
                return fail("`patches` of `{}` must be an array of strings", package.name);
            }
            package.patches.push_back(patch.as_string());
        }
    }
    return package;
}

Result<Lockfile> parse_lockfile(const toml::Table& doc) {
    std::int64_t version = 1;
    if (const auto* v = toml::find(doc, "version"); v != nullptr) {
        if (!v->is_integer() || v->as_integer() < 1 || v->as_integer() > Lockfile::kRevisionVersion) {
            return fail("unsupported lockfile version; delete it and run `cx update`");
        }
        version = v->as_integer();
    }
    Lockfile lockfile;
    const auto* packages = toml::find(doc, "package");
    if (packages == nullptr) {
        return lockfile;
    }
    if (!packages->is_array()) {
        return fail("`package` must be an array of tables");
    }
    for (const auto& entry : packages->as_array()) {
        auto package = parse_entry(entry, version);
        if (!package) {
            return forward_error(package);
        }
        lockfile.packages.push_back(std::move(*package));
    }
    return lockfile;
}

std::string string_array(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        out += (i == 0 ? "" : ", ") + toml::quote(items[i]);
    }
    return out + "]";
}

} // namespace

Result<Lockfile> parse_lockfile_text(std::string_view text) { return toml::parse(text).and_then(parse_lockfile); }

Result<Lockfile> load_lockfile(const std::filesystem::path& path) {
    if (!fs::exists(path)) {
        return Lockfile{};
    }
    return fs::read_file(path).and_then([&](const std::string& text) -> Result<Lockfile> {
        if (has_conflict_markers(text)) {
            return fail("`{}` has merge conflicts; run `cx lock` to resolve them", path.string());
        }
        return parse_lockfile_text(text)
            .transform_error(in_source(path.string(), text))
            .transform_error(context(std::format("`{}` is malformed", path.string())));
    });
}

namespace {

bool starts_with_marker(std::string_view line, std::string_view marker) {
    // Git writes the marker, then a space and a label, or nothing.
    return line.starts_with(marker) && (line.size() == marker.size() || line[marker.size()] == ' ');
}

} // namespace

bool has_conflict_markers(std::string_view text) {
    for (auto part : text | std::views::split('\n')) {
        if (starts_with_marker(std::string_view{part.begin(), part.end()}, "<<<<<<<")) {
            return true;
        }
    }
    return false;
}

bool same_lockfile_text(std::string_view file, std::string_view serialized) {
    std::size_t i = 0;
    for (const char c : serialized) {
        if (c == '\n' && i + 1 < file.size() && file[i] == '\r' && file[i + 1] == '\n') {
            ++i;
        }
        if (i == file.size() || file[i] != c) {
            return false;
        }
        ++i;
    }
    return i == file.size();
}

Result<ConflictedLockfile> parse_conflicted_lockfile(std::string_view text) {
    enum class State { Shared, Ours, Base, Theirs };
    State state = State::Shared;
    std::string ours;
    std::string base;
    std::string theirs;
    bool has_base = false;
    std::size_t number = 0;
    for (auto part : text | std::views::split('\n')) {
        ++number;
        std::string line{part.begin(), part.end()};
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto unexpected = [&] { return fail("unexpected conflict marker on line {} of cx.lock", number); };
        if (starts_with_marker(line, "<<<<<<<")) {
            if (state != State::Shared) {
                return unexpected();
            }
            state = State::Ours;
            continue;
        }
        if (starts_with_marker(line, "|||||||")) {
            if (state != State::Ours) {
                return unexpected();
            }
            state = State::Base;
            has_base = true;
            continue;
        }
        if (line == "=======") {
            if (state != State::Ours && state != State::Base) {
                return unexpected();
            }
            state = State::Theirs;
            continue;
        }
        if (starts_with_marker(line, ">>>>>>>")) {
            if (state != State::Theirs) {
                return unexpected();
            }
            state = State::Shared;
            continue;
        }
        line += '\n';
        switch (state) {
        case State::Shared:
            ours += line;
            base += line;
            theirs += line;
            break;
        case State::Ours: ours += line; break;
        case State::Base: base += line; break;
        case State::Theirs: theirs += line; break;
        }
    }
    if (state != State::Shared) {
        return fail("cx.lock ends inside a merge conflict");
    }
    const auto side = [](const std::string& side_text, std::string_view name) {
        return parse_lockfile_text(side_text).transform_error(
            context(std::format("the {} side of the conflict in cx.lock is not a valid lockfile", name)));
    };
    ConflictedLockfile out;
    auto parsed_ours = side(ours, "first");
    if (!parsed_ours) {
        return forward_error(parsed_ours);
    }
    auto parsed_theirs = side(theirs, "second");
    if (!parsed_theirs) {
        return forward_error(parsed_theirs);
    }
    out.ours = std::move(*parsed_ours);
    out.theirs = std::move(*parsed_theirs);
    if (has_base) {
        auto parsed_base = side(base, "base");
        if (!parsed_base) {
            return forward_error(parsed_base);
        }
        out.base = std::move(*parsed_base);
    }
    return out;
}

namespace {

/// The same choice: version, revision, source, commit and patches (dependency lists follow from them).
bool same_choice(const LockedPackage& a, const LockedPackage& b) {
    return a.version == b.version && a.revision == b.revision && a.source == b.source && a.commit == b.commit &&
           a.patches == b.patches;
}

/// Whether `side` changed `name` since `base` (a package new on that side counts as a change).
bool changed(const LockedPackage& entry, const std::optional<Lockfile>& base) {
    if (!base) {
        return false;
    }
    const auto* before = base->find(entry.name);
    return before == nullptr || !same_choice(*before, entry);
}

/// Ours, unless theirs is the newer version (unparsable versions: ours).
bool theirs_is_newer(const LockedPackage& ours, const LockedPackage& theirs) {
    auto a = Version::parse(ours.version);
    auto b = Version::parse(theirs.version);
    return a && b && (*a < *b || (*a == *b && ours.revision < theirs.revision));
}

} // namespace

LockMerge merge_lockfiles(const Lockfile& ours, const Lockfile& theirs, const std::optional<Lockfile>& base) {
    LockMerge out;
    std::set<std::string> names;
    for (const auto& p : ours.packages) {
        names.insert(p.name);
    }
    for (const auto& p : theirs.packages) {
        names.insert(p.name);
    }
    for (const auto& name : names) {
        const auto* a = ours.find(name);
        const auto* b = theirs.find(name);
        if (b == nullptr || (a != nullptr && same_choice(*a, *b))) {
            out.merged.packages.push_back(*a);
            out.sides[name] = b == nullptr ? MergeSide::Ours : MergeSide::Both;
            continue;
        }
        if (a == nullptr) {
            out.merged.packages.push_back(*b);
            out.sides[name] = MergeSide::Theirs;
            continue;
        }
        const bool a_changed = changed(*a, base);
        const bool b_changed = changed(*b, base);
        bool take_theirs = false;
        if (a_changed != b_changed) {
            take_theirs = b_changed; // the side that did something wins over the one that didn't
        } else if (a->version != b->version || a->revision != b->revision) {
            take_theirs = theirs_is_newer(*a, *b);
        } else if (a->source != b->source || a->commit != b->commit) {
            out.conflicts.push_back(name); // same version, different commit or source: no order
        }
        out.merged.packages.push_back(take_theirs ? *b : *a);
        out.alternatives.push_back(take_theirs ? *a : *b);
        out.sides[name] = take_theirs ? MergeSide::Theirs : MergeSide::Ours;
    }
    return out;
}

std::string serialize_lockfile(const Lockfile& lockfile) {
    auto packages = lockfile.packages;
    std::ranges::stable_sort(packages, {}, [](const LockedPackage& p) { return std::tie(p.name, p.source); });

    std::string out = "# This file is generated by cx. It is not intended for manual editing.\n";
    const bool revisions = std::ranges::any_of(packages, [](const LockedPackage& p) { return p.revision != 1; });
    out += std::format("version = {}\n", revisions ? Lockfile::kRevisionVersion : Lockfile::kVersion);
    for (auto& p : packages) {
        std::ranges::sort(p.dependencies);
        out += std::format("\n[[package]]\nname = {}\nversion = {}\n", toml::quote(p.name), toml::quote(p.version));
        if (p.revision != 1) {
            out += std::format("revision = {}\n", p.revision);
        }
        out += std::format("source = {}\n", toml::quote(p.source));
        if (p.commit) {
            out += std::format("commit = {}\n", toml::quote(*p.commit));
        }
        if (p.checksum) {
            out += std::format("checksum = {}\n", toml::quote(*p.checksum));
        }
        out += std::format("dependencies = {}\n", string_array(p.dependencies));
        if (!p.patches.empty()) {
            out += std::format("patches = {}\n", string_array(p.patches)); // in the order they apply
        }
    }
    return out;
}

Result<void> save_lockfile(const std::filesystem::path& path, const Lockfile& lockfile) {
    return fs::write_if_changed(path, serialize_lockfile(lockfile)).transform([](bool) {});
}

} // namespace cx
