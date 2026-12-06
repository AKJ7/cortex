/**
 * @file external.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Finding `cx-<name>` programs, expanding aliases, and "did you mean" suggestions.
 */
#include "cx/cli/external.hpp"

#include "cx/buildsys/install.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <numeric>
#include <system_error>

namespace cx::cli::external {
namespace {

constexpr std::string_view kPrefix = "cx-";

/// The subcommand a file in a search directory stands for: "cx-hello" -> "hello". On
/// Windows only programs count, and their extension is dropped.
std::optional<std::string> subcommand_of(const std::filesystem::path& file) {
    auto name = file.filename().string();
#ifdef _WIN32
    auto ext = file.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".exe" && ext != ".com") {
        return std::nullopt;
    }
    name = file.stem().string();
#endif
    if (!name.starts_with(kPrefix) || name.size() == kPrefix.size()) {
        return std::nullopt;
    }
    return name.substr(kPrefix.size());
}

/// Edit distance in which swapping two neighboring letters ("buidl") is one edit, as
/// are inserting, deleting and replacing one (optimal string alignment).
std::size_t distance(std::string_view a, std::string_view b) {
    std::vector<std::vector<std::size_t>> d(a.size() + 1, std::vector<std::size_t>(b.size() + 1));
    for (std::size_t i = 0; i <= a.size(); ++i) {
        d[i][0] = i;
    }
    std::iota(d[0].begin(), d[0].end(), std::size_t{0});
    for (std::size_t i = 1; i <= a.size(); ++i) {
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
            d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
                d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
            }
        }
    }
    return d[a.size()][b.size()];
}

} // namespace

std::vector<std::filesystem::path> search_dirs() {
    auto dirs = process::path_directories();
    const auto add = [&](const std::filesystem::path& dir) {
        if (!std::ranges::contains(dirs, dir)) {
            dirs.push_back(dir);
        }
    };
    if (auto root = install::default_root(); root && root->is_absolute()) {
        add(*root / "bin");
    }
    if (auto home = fs::cache_dir(); home && home->is_absolute()) {
        add(*home / "bin");
    }
    return dirs;
}

std::optional<std::filesystem::path> find(std::string_view name, const std::vector<std::filesystem::path>& dirs) {
    // A name with a separator could reach outside the search directories.
    if (name.empty() || name.find_first_of("/\\") != std::string_view::npos || name.starts_with('.')) {
        return std::nullopt;
    }
    return process::find_program_in(std::format("{}{}", kPrefix, name), dirs);
}

std::map<std::string, std::filesystem::path> list(const std::vector<std::filesystem::path>& dirs) {
    std::map<std::string, std::filesystem::path> out;
    for (const auto& dir : dirs) {
        std::error_code ec;
        for (std::filesystem::directory_iterator it{dir, ec}, end; !ec && it != end; it.increment(ec)) {
            const auto name = subcommand_of(it->path());
            if (!name || out.contains(*name)) {
                continue;
            }
            // Only what find() would run, e.g. executable on POSIX.
            if (auto program = process::find_program_in(it->path().filename().string(), {dir})) {
                out.emplace(*name, *program);
            }
        }
    }
    return out;
}

Result<std::optional<std::vector<std::string>>> expand_alias(std::string_view name, const config::Config& config,
                                                             std::span<const std::string> builtins) {
    auto alias = config.alias(name);
    if (!alias) {
        return std::optional<std::vector<std::string>>{};
    }
    const auto& [words, origin] = *alias;
    if (std::ranges::contains(builtins, name)) {
        term::warn(
            std::format("the alias `{}` in {} is ignored, because `{}` is a built-in command", name, origin, name));
        return std::optional<std::vector<std::string>>{};
    }
    if (words.empty()) {
        return fail("the alias `{}` in {} is empty", name, origin);
    }
    if (!std::ranges::contains(builtins, words.front()) && config.alias(words.front())) {
        return fail("the alias `{}` in {} refers to the alias `{}`; an alias must start with a command, not another "
                    "alias",
                    name, origin, words.front());
    }
    return std::optional{words};
}

std::optional<std::string> suggest(std::string_view name, std::span<const std::string> candidates) {
    // Close enough to be a typo: a third of the name, at least one edit, at most three.
    const std::size_t limit = std::clamp<std::size_t>(name.size() / 3, 1, 3);
    std::optional<std::string> best;
    std::size_t best_distance = limit + 1;
    for (const auto& candidate : candidates) {
        const auto d = distance(name, candidate);
        if (d < best_distance || (d == best_distance && best && candidate < *best)) {
            best = candidate;
            best_distance = d;
        }
    }
    return best_distance <= limit ? best : std::nullopt;
}

} // namespace cx::cli::external
