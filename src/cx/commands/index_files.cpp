/**
 * @file index_files.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading and editing an index's files for the `cx index` commands.
 */
#include "cx/commands/index_files.hpp"

#include "cx/fetch/http.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/search.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <random>
#include <ranges>
#include <system_error>

namespace cx::index_tools {
namespace {

using registry::IndexVersion;
using std::filesystem::path;

std::vector<std::string> lines_of(std::string_view text) {
    std::vector<std::string> out;
    for (const auto part : text | std::views::split('\n')) {
        out.emplace_back(part.begin(), part.end());
    }
    if (!out.empty() && out.back().empty()) {
        out.pop_back(); // what follows the last line's end
    }
    return out;
}

std::string_view trimmed(std::string_view line) {
    const auto first = line.find_first_not_of(" \t\r");
    return first == std::string_view::npos ? std::string_view{}
                                           : line.substr(first, line.find_last_not_of(" \t\r") + 1 - first);
}

/// Whether a line sets `key`.
bool sets(std::string_view line, std::string_view key) {
    line = trimmed(line);
    return line.starts_with(key) && trimmed(line.substr(key.size())).starts_with('=');
}

/// Puts the comment of the file's last `link-all` line on the same line of a new entry: it says why the
/// check doesn't apply, which is as true for the next version or revision.
std::string keep_link_all_comment(std::string entry, std::string_view file) {
    const auto lines = lines_of(file);
    for (std::size_t i = lines.size(); i-- > 0;) {
        if (!sets(lines[i], "link-all")) {
            continue;
        }
        const auto at = entry.find("\nlink-all = ");
        if (at == std::string::npos) {
            return entry;
        }
        const auto end = entry.find('\n', at + 1);
        if (const auto comment = lines[i].find('#'); comment != std::string::npos) {
            entry.insert(end, " " + lines[i].substr(comment));
        } else if (i > 0 && trimmed(lines[i - 1]).starts_with('#')) {
            entry.insert(at + 1, lines[i - 1] + "\n");
        }
        return entry;
    }
    return entry;
}

} // namespace

Result<TempDir> TempDir::create() {
    std::error_code ec;
    const auto base = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec);
    if (ec) {
        return fail("could not find the temporary directory: {}", ec.message());
    }
    std::random_device random;
    auto dir = base / std::format("cx-index-{:08x}{:08x}", random(), random());
    return fs::create_directories(dir).transform([&] { return TempDir{std::move(dir)}; });
}

TempDir::~TempDir() {
    if (!dir_.empty()) {
        (void)fs::remove_all(dir_);
    }
}

/// Every revision of every version in a package's file, none when the index doesn't have it.
Result<std::vector<IndexVersion>> revisions_of(const path& index, const std::string& name) {
    const auto file = index / registry::index_path(name);
    if (!fs::exists(file)) {
        return std::vector<IndexVersion>{};
    }
    return fs::read_file(file).and_then(
        [&](const std::string& text) { return registry::parse_index_file(text, name, file.string()); });
}

/// The same with one entry per version: the revision cx uses.
Result<std::vector<IndexVersion>> versions_of(const path& index, const std::string& name) {
    return revisions_of(index, name).transform(registry::current_revisions);
}

path overlay_dir(const path& index, const std::string& name, const IndexVersion& entry) {
    return index / "overlays" / package_file_name(name) / registry::revision_label(entry);
}

/// Appends an entry (with `notes` above it) to a package's file and writes its overlay files.
Result<void> add_entry(const path& index, const std::string& name, const IndexVersion& entry,
                       const std::map<std::string, std::string>& overlay, const std::vector<std::string>& notes) {
    for (const auto& [file, text] : overlay) {
        if (auto written = fs::write_file(overlay_dir(index, name, entry) / file, text); !written) {
            return written;
        }
    }
    const auto file = index / registry::index_path(name);
    return (fs::exists(file) ? fs::read_file(file) : Result<std::string>{""})
        .and_then([&](std::string text) {
            if (!text.empty()) {
                text += text.ends_with("\n\n") ? "" : (text.ends_with('\n') ? "\n" : "\n\n");
            }
            for (const auto& note : notes) {
                std::string line = note;
                std::ranges::replace_if(line, [](char c) { return static_cast<unsigned char>(c) < 0x20; }, ' ');
                text += "# TODO: " + line + "\n";
            }
            text += keep_link_all_comment(registry::serialize_index_version(entry), text);
            return fs::write_file(file, text);
        })
        .and_then([&] { return registry::update_search_file(index, name); });
}

Result<std::string> download(const std::string& url) {
    term::status("Downloading", "{}", url);
    return http::get({.url = url}).and_then([&](http::Response response) -> Result<std::string> {
        if (!response.ok()) {
            return fail_kind(ErrorKind::Network, "`{}` answered HTTP {}", url, response.status);
        }
        return std::move(response.body);
    });
}

Result<std::string> edit_overlay_fields(const std::string& text, const IndexVersion& entry, const std::string& name) {
    auto lines = lines_of(text);
    const auto is_header = [&](std::size_t i) { return trimmed(lines[i]).starts_with('['); };
    const auto is_version = [&](std::size_t i) { return trimmed(lines[i]).starts_with("[[version]]"); };
    // The entry's block: from its [[version]] to the next one.
    std::size_t begin = lines.size();
    std::size_t end = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!is_version(i)) {
            continue;
        }
        std::size_t next = i + 1;
        while (next < lines.size() && !is_version(next)) {
            ++next;
        }
        std::string block;
        for (std::size_t k = i; k < next; ++k) {
            block += lines[k] + "\n";
        }
        auto parsed = registry::parse_index_file(block, name, name);
        if (!parsed) {
            return forward_error(parsed);
        }
        if (parsed->size() == 1 && parsed->front().version == entry.version &&
            parsed->front().revision == entry.revision) {
            begin = i;
            end = next;
            break;
        }
    }
    if (begin == lines.size()) {
        return fail("the index has no entry for `{}` {}", name, registry::revision_label(entry));
    }
    std::vector<std::string> out(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(begin));
    // The notes of `cx index import` right above it.
    std::size_t notes = out.size();
    while (notes > 0 && trimmed(out[notes - 1]).starts_with('#')) {
        --notes;
    }
    const auto solved = std::ranges::remove_if(out.begin() + static_cast<std::ptrdiff_t>(notes), out.end(),
                                               [](const std::string& line) {
                                                   return line.starts_with(std::format("# TODO: {}", kNoCMakeNote)) ||
                                                          line.starts_with(std::format("# TODO: {}", kNoTargetNote));
                                               });
    out.erase(solved.begin(), solved.end());

    std::string targets;
    for (const auto& target : entry.targets) {
        targets += (targets.empty() ? "" : ", ") + toml::quote(target);
    }
    std::vector<std::string> overlay;
    for (const auto& [file, checksum] : entry.overlay) {
        overlay.push_back(std::format("{} = {}", toml::format_key(file), toml::quote(checksum)));
    }
    bool in_head = true;
    bool in_overlay = false;
    bool wrote_targets = entry.targets.empty();
    bool wrote_overlay = overlay.empty();
    std::size_t last = out.size(); // after the last line that isn't blank or a comment
    std::size_t head_end = 0;
    for (std::size_t i = begin; i < end; ++i) {
        if (i > begin && is_header(i)) {
            in_head = false;
            in_overlay = trimmed(lines[i]).starts_with("[version.overlay]");
            if (in_overlay) {
                if (overlay.empty()) {
                    continue;
                }
                out.push_back(lines[i]);
                out.insert(out.end(), overlay.begin(), overlay.end());
                wrote_overlay = true;
                last = out.size();
                continue;
            }
        } else if (in_head && !entry.targets.empty() && sets(lines[i], "targets")) {
            auto depth = std::ranges::count(lines[i], '[') - std::ranges::count(lines[i], ']');
            while (depth > 0 && i + 1 < end) {
                ++i;
                depth += std::ranges::count(lines[i], '[') - std::ranges::count(lines[i], ']');
            }
            out.push_back(std::format("targets = [{}]", targets));
            wrote_targets = true;
            last = head_end = out.size();
            continue;
        } else if (in_overlay && !trimmed(lines[i]).empty() && !trimmed(lines[i]).starts_with('#')) {
            continue; // an old checksum
        }
        out.push_back(lines[i]);
        if (!trimmed(lines[i]).empty() && !trimmed(lines[i]).starts_with('#')) {
            last = out.size();
            if (in_head) {
                head_end = last;
            }
        }
    }
    if (!wrote_overlay) {
        overlay.insert(overlay.begin(), {"", "[version.overlay]"});
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(last), overlay.begin(), overlay.end());
    }
    if (!wrote_targets) {
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(head_end), std::format("targets = [{}]", targets));
    }
    out.insert(out.end(), lines.begin() + static_cast<std::ptrdiff_t>(end), lines.end());
    std::string result;
    for (const auto& line : out) {
        result += line + "\n";
    }
    // Written by hand, an entry can have a form this doesn't know (`overlay = { ... }`).
    const auto check = registry::parse_index_file(result, name, name);
    const auto edited =
        check ? std::ranges::find_if(
                    *check,
                    [&](const IndexVersion& v) { return v.version == entry.version && v.revision == entry.revision; })
              : std::vector<IndexVersion>::const_iterator{};
    if (!check || edited == check->end() || edited->overlay != entry.overlay || edited->targets != entry.targets) {
        return fail("cx can't edit the entry of `{}` {} as it is written; give it a `[version.overlay]` table", name,
                    entry.version);
    }
    return result;
}

} // namespace cx::index_tools
