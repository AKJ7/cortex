/**
 * @file reproducible.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Path maps, `SOURCE_DATE_EPOCH` and output hashes for reproducible builds (roadmap 52).
 */
#include "cx/buildsys/reproducible.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <ranges>

namespace cx::reproducible {
namespace {

bool all_digits(std::string_view text) {
    return !text.empty() && std::ranges::all_of(text, [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string trimmed(std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) {
        return {};
    }
    return std::string{text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1)};
}

} // namespace

std::vector<std::string> prefix_maps(const std::filesystem::path& project,
                                     const std::optional<std::filesystem::path>& cache) {
    std::vector<std::string> out{std::format("{}={}", project.lexically_normal().generic_string(), kProjectPrefix)};
    if (cache) {
        out.push_back(std::format("{}={}", cache->lexically_normal().generic_string(), kCachePrefix));
    }
    // A trailing slash would only map paths below it, not the directory itself.
    for (auto& map : out) {
        const auto eq = map.find('=');
        if (eq > 1 && map[eq - 1] == '/') {
            map.erase(eq - 1, 1);
        }
    }
    return out;
}

Result<std::string> source_date_epoch(const std::optional<std::string>& from_environment,
                                      const std::optional<std::string>& last_commit) {
    if (from_environment && !from_environment->empty()) {
        if (!all_digits(*from_environment)) {
            return fail("`SOURCE_DATE_EPOCH` must be a number of seconds since 1970, not `{}`", *from_environment);
        }
        return *from_environment;
    }
    if (last_commit && all_digits(*last_commit)) {
        return *last_commit;
    }
    return std::string{"0"};
}

std::optional<std::string> last_commit_time(const std::filesystem::path& dir) {
    if (!process::find_program("git")) {
        return std::nullopt;
    }
    auto out = process::run({"git", "-C", dir.string(), "log", "-1", "--format=%ct"},
                            {.capture_stdout = true, .silence_stderr = true});
    if (!out || out->exit_code != 0) {
        return std::nullopt;
    }
    auto text = trimmed(out->stdout_text);
    return all_digits(text) ? std::optional{text} : std::nullopt;
}

Result<Outputs> hash_outputs(const std::filesystem::path& output_dir, const std::vector<std::filesystem::path>& files) {
    Outputs out;
    for (const auto& file : files) {
        if (!fs::is_regular_file(file)) {
            continue;
        }
        auto bytes = fs::read_file(file);
        if (!bytes) {
            return forward_error(bytes);
        }
        out.insert_or_assign(file.lexically_relative(output_dir).generic_string(), sha256_hex(*bytes));
    }
    return out;
}

std::string format_outputs(const Outputs& outputs) {
    std::string out;
    for (const auto& [file, hash] : outputs) {
        out += std::format("{}  {}\n", hash, file);
    }
    return out;
}

Result<Outputs> parse_outputs(std::string_view text) {
    Outputs out;
    std::size_t number = 0;
    for (auto part : text | std::views::split('\n')) {
        ++number;
        std::string_view line{part.begin(), part.end()};
        if (line.empty()) {
            continue;
        }
        const auto sep = line.find("  ");
        if (sep != 64 || line.size() <= 66) {
            return fail("line {} of `{}` is not `<sha256>  <path>`", number, kOutputsFile);
        }
        out.insert_or_assign(std::string{line.substr(66)}, std::string{line.substr(0, 64)});
    }
    return out;
}

Comparison compare(const Outputs& first, const Outputs& second) {
    Comparison out;
    for (const auto& [file, hash] : first) {
        auto it = second.find(file);
        if (it == second.end()) {
            out.missing.push_back(file);
        } else if (it->second != hash) {
            out.differ.push_back(file);
        }
    }
    for (const auto& [file, _] : second) {
        if (!first.contains(file)) {
            out.missing.push_back(file);
        }
    }
    std::ranges::sort(out.missing);
    return out;
}

} // namespace cx::reproducible
