/**
 * @file watch.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The watched files of `cx watch`, snapshots of them, and its commands.
 */
#include "cx/commands/watch.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace cx::watch {
namespace {

using std::filesystem::path;

constexpr std::array kDirs{"src", "include", "tests", "examples", "benches", "fuzz"};

/// Whether a path inside a watched directory is in a `target/` or `.git/` below it.
bool ignored(const path& relative) {
    return std::ranges::any_of(relative, [](const path& part) { return part == "target" || part == ".git"; });
}

void add(Snapshot& out, const path& file) {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(file, ec);
    if (ec) {
        return;
    }
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) {
        return;
    }
    out.insert_or_assign(file,
                         Stamp{.mtime = static_cast<std::int64_t>(time.time_since_epoch().count()), .size = size});
}

/// The directory a glob's files are in: its part before the first wildcard.
path glob_base(const std::string& glob) {
    path base;
    for (const auto& part : path{glob}) {
        const auto text = part.string();
        if (text.find_first_of("*?[") != std::string::npos) {
            break;
        }
        base /= part;
    }
    return base;
}

} // namespace

Spec spec_for(const std::vector<const Manifest*>& packages, const path& root) {
    Spec spec;
    std::set<path> files;
    for (const auto* m : packages) {
        for (const auto* dir : kDirs) {
            spec.dirs.push_back(m->root / dir);
        }
        files.insert(m->root / kManifestName);
        files.insert(m->root / "build.cmake");
        for (const auto& g : m->generators) {
            for (const auto& input : g.inputs) {
                spec.globs.emplace_back(m->root, input);
            }
        }
    }
    files.insert(root / kManifestName);
    files.insert(root / kLockfileName);
    spec.files.assign(files.begin(), files.end());
    return spec;
}

Snapshot snapshot(const Spec& spec) {
    Snapshot out;
    for (const auto& dir : spec.dirs) {
        if (auto listed = fs::list_files(dir, true)) {
            for (const auto& file : *listed) {
                if (!ignored(file.lexically_relative(dir))) {
                    add(out, file);
                }
            }
        }
    }
    for (const auto& file : spec.files) {
        add(out, file);
    }
    for (const auto& [root, glob] : spec.globs) {
        const auto base = root / glob_base(glob);
        if (fs::is_regular_file(base)) {
            add(out, base);
            continue;
        }
        if (auto listed = fs::list_files(base, true)) {
            for (const auto& file : *listed) {
                const auto relative = file.lexically_relative(root);
                if (!ignored(relative) && fs::glob_match(glob, relative.generic_string())) {
                    add(out, file);
                }
            }
        }
    }
    return out;
}

std::vector<path> changes(const Snapshot& before, const Snapshot& after) {
    std::vector<path> out;
    for (const auto& [file, stamp] : after) {
        const auto old = before.find(file);
        if (old == before.end() || !(old->second == stamp)) {
            out.push_back(file);
        }
    }
    for (const auto& [file, stamp] : before) {
        if (!after.contains(file)) {
            out.push_back(file);
        }
    }
    std::ranges::sort(out);
    return out;
}

Result<std::vector<std::vector<std::string>>> commands(const std::vector<std::string>& command,
                                                       const std::vector<std::string>& exec) {
    if (!command.empty() && !exec.empty()) {
        return fail("give the command either directly (`cx watch {}`) or with `-x`, not both", command.front());
    }
    if (exec.empty()) {
        return std::vector<std::vector<std::string>>{command.empty() ? std::vector<std::string>{"check"} : command};
    }
    std::vector<std::vector<std::string>> out;
    for (const auto& text : exec) {
        std::vector<std::string> words;
        std::string word;
        for (const char c : text + " ") {
            if (c == ' ' || c == '\t') {
                if (!word.empty()) {
                    words.push_back(std::move(word));
                    word.clear();
                }
            } else {
                word += c;
            }
        }
        // `-x 'cx fmt'` and `-x fmt` mean the same: cx runs cx commands only.
        if (!words.empty() && (words.front() == "cx" || words.front() == "cx.exe")) {
            words.erase(words.begin());
        }
        if (words.empty()) {
            return fail("`-x '{}'` has no command; write it like `-x 'cx test'`", text);
        }
        out.push_back(std::move(words));
    }
    return out;
}

} // namespace cx::watch
