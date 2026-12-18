/**
 * @file skills.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Listing the agent skills compiled into cx, and writing them into a skills directory.
 */
#include "cx/commands/skills.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <string>

namespace cx::skills {
namespace {

/** The skill a file belongs to: the first component of its path. */
std::string_view skill_of(std::string_view path) { return path.substr(0, path.find('/')); }

std::string text_of(const EmbeddedFile& file) { return {file.bytes.begin(), file.bytes.end()}; }

} // namespace

std::string description(std::string_view text) {
    // The front matter is the block between the first two `---` lines.
    if (!text.starts_with("---")) {
        return {};
    }
    const auto end = text.find("\n---", 3);
    const auto front = text.substr(0, end == std::string_view::npos ? text.size() : end);
    constexpr std::string_view kKey = "\ndescription:";
    const auto at = front.find(kKey);
    if (at == std::string_view::npos) {
        return {};
    }
    auto value = front.substr(at + kKey.size());
    value = value.substr(0, value.find('\n'));
    while (!value.empty() && value.front() == ' ') {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\r')) {
        value.remove_suffix(1);
    }
    return std::string{value};
}

std::vector<Skill> list(std::span<const EmbeddedFile> files) {
    std::map<std::string, Skill> skills;
    std::set<std::string> with_skill_md;
    for (const auto& file : files) {
        const auto name = std::string{skill_of(file.path)};
        auto& skill = skills[name];
        skill.name = name;
        ++skill.files;
        if (file.path == name + "/SKILL.md") {
            with_skill_md.insert(name);
            skill.description = description(text_of(file));
        }
    }
    std::vector<Skill> out;
    for (auto& [name, skill] : skills) {
        if (with_skill_md.contains(name)) {
            out.push_back(std::move(skill));
        }
    }
    return out;
}

Result<std::size_t> install(std::span<const EmbeddedFile> files, const std::filesystem::path& dir,
                            const std::vector<std::string>& names) {
    const auto known = list(files);
    for (const auto& name : names) {
        if (!std::ranges::contains(known, name, &Skill::name)) {
            std::string available;
            for (const auto& skill : known) {
                available += (available.empty() ? "`" : ", `") + skill.name + "`";
            }
            return fail_kind(ErrorKind::Usage, "this cx has no skill `{}`; it has {}", name, available);
        }
    }
    std::size_t written = 0;
    for (const auto& file : files) {
        const auto name = std::string{skill_of(file.path)};
        if (!std::ranges::contains(known, name, &Skill::name) ||
            (!names.empty() && !std::ranges::contains(names, name))) {
            continue;
        }
        const auto target = dir / std::filesystem::path{std::string{file.path}};
        auto done = fs::create_directories(target.parent_path()).and_then([&] {
            return fs::write_if_changed(target, text_of(file));
        });
        if (!done) {
            return forward_error(done);
        }
        ++written;
    }
    return written;
}

} // namespace cx::skills
