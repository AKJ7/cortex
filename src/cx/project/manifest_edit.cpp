#include "cx/project/manifest_edit.hpp"

#include "cx/formats/toml.hpp"

#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <vector>

namespace cx {
namespace {

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = s.find_last_not_of(" \t\r");
    return s.substr(first, last - first + 1);
}

std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> lines;
    for (auto part : text | std::views::split('\n')) {
        lines.emplace_back(part.begin(), part.end());
    }
    // A trailing newline produces one empty element; drop it (re-added on join).
    if (!lines.empty() && lines.back().empty()) {
        lines.pop_back();
    }
    return lines;
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    for (const auto& line : lines) {
        out += line;
        out += '\n';
    }
    return out;
}

/// If the line is a table header, returns its (unparsed, trimmed) name.
std::optional<std::string> header_name(std::string_view line) {
    auto t = trim(line);
    if (!t.starts_with('[')) {
        return std::nullopt;
    }
    if (auto hash = t.find('#'); hash != std::string_view::npos) {
        t = trim(t.substr(0, hash));
    }
    while (t.starts_with('[')) {
        t.remove_prefix(1);
    }
    while (t.ends_with(']')) {
        t.remove_suffix(1);
    }
    std::string name;
    for (char c : trim(t)) {
        if (c != ' ' && c != '\t') {
            name += c;
        }
    }
    return name;
}

/// If the line is `key = ...`, returns the (unquoted) key.
std::optional<std::string> entry_key(std::string_view line) {
    const auto t = trim(line);
    if (t.empty() || t.starts_with('#') || t.starts_with('[')) {
        return std::nullopt;
    }
    const auto eq = t.find('=');
    if (eq == std::string_view::npos) {
        return std::nullopt;
    }
    auto key = trim(t.substr(0, eq));
    if (key.size() >= 2 && (key.front() == '"' || key.front() == '\'') && key.back() == key.front()) {
        key = key.substr(1, key.size() - 2);
    }
    return std::string{key};
}

/// A dotted table name without whitespace and quoting, so `target.'cfg(unix)'.dependencies`
/// and `target."cfg(unix)".dependencies` compare equal.
std::string normalize(std::string_view name) {
    std::string out;
    for (char c : name) {
        if (c != ' ' && c != '\t' && c != '\'' && c != '"' && c != '\\') {
            out += c;
        }
    }
    return out;
}

bool is_header(std::string_view line, std::string_view section) {
    const auto name = header_name(line);
    return name && normalize(*name) == normalize(section);
}

struct SectionRange {
    std::size_t header;
    std::size_t end; // one past the last line of the section
};

std::optional<SectionRange> find_section(const std::vector<std::string>& lines, std::string_view section) {
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (is_header(lines[i], section)) {
            std::size_t end = i + 1;
            while (end < lines.size() && !header_name(lines[end])) {
                ++end;
            }
            return SectionRange{i, end};
        }
    }
    return std::nullopt;
}

Result<std::vector<std::string>> reject_table_form(std::vector<std::string> lines, std::string_view section,
                                                   std::string_view name) {
    const auto dotted = std::format("{}.{}", section, toml::format_key(name));
    for (const auto& line : lines) {
        if (is_header(line, dotted)) {
            return fail("`{}` is declared as a [{}] table; edit cx.toml by hand", name, dotted);
        }
    }
    return lines;
}

std::string upsert_lines(std::vector<std::string> lines, std::string_view section, std::string_view name,
                         std::string_view inline_value) {
    const auto entry = std::format("{} = {}", toml::format_key(name), inline_value);

    const auto range = find_section(lines, section);
    if (!range) {
        if (!lines.empty() && !trim(lines.back()).empty()) {
            lines.emplace_back();
        }
        lines.push_back(std::format("[{}]", section));
        lines.push_back(entry);
        return join_lines(lines);
    }

    std::size_t insert_at = range->header + 1;
    for (std::size_t i = range->header + 1; i < range->end; ++i) {
        if (auto key = entry_key(lines[i])) {
            if (*key == name) {
                lines[i] = entry;
                return join_lines(lines);
            }
            insert_at = i + 1;
        }
    }
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert_at), entry);
    return join_lines(lines);
}

/// Replaces the string literal that starts at or after `from` in `line` with `value`.
/// nullopt when there is no complete string there.
std::optional<std::string> replace_string(std::string_view line, std::size_t from, std::string_view value) {
    const auto open = line.find_first_of("\"'", from);
    if (open == std::string_view::npos) {
        return std::nullopt;
    }
    const char quote = line[open];
    std::size_t close = open + 1;
    while (close < line.size() && line[close] != quote) {
        close += quote == '"' && line[close] == '\\' ? 2 : 1;
    }
    if (close >= line.size()) {
        return std::nullopt;
    }
    return std::format("{}{}{}", line.substr(0, open), toml::quote(value), line.substr(close + 1));
}

/// Where the value of `key = ...` starts inside an inline table, or nullopt.
std::optional<std::size_t> inline_key_value(std::string_view text, std::string_view key) {
    for (auto pos = text.find(key); pos != std::string_view::npos; pos = text.find(key, pos + 1)) {
        const bool starts =
            pos == 0 || text[pos - 1] == '{' || text[pos - 1] == ',' || text[pos - 1] == ' ' || text[pos - 1] == '\t';
        auto after = pos + key.size();
        while (after < text.size() && (text[after] == ' ' || text[after] == '\t')) {
            ++after;
        }
        if (starts && after < text.size() && text[after] == '=') {
            return after + 1;
        }
    }
    return std::nullopt;
}

} // namespace

Result<std::string> set_dependency_requirement(std::string_view manifest, std::string_view section,
                                               std::string_view name, std::string_view requirement) {
    auto lines = split_lines(manifest);
    if (const auto range = find_section(lines, section)) {
        for (std::size_t i = range->header + 1; i < range->end; ++i) {
            if (entry_key(lines[i]) != name) {
                continue;
            }
            const std::string_view line = lines[i];
            const auto eq = line.find('=');
            const auto value = line.find_first_not_of(" \t", eq + 1);
            std::optional<std::string> replaced;
            if (value != std::string_view::npos && line[value] == '{') {
                if (const auto at = inline_key_value(line.substr(value), "version")) {
                    replaced = replace_string(line, value + *at, requirement);
                }
            } else if (value != std::string_view::npos) {
                replaced = replace_string(line, value, requirement);
            }
            if (!replaced) {
                return fail("`{}` in [{}] has no version requirement cx can change; edit cx.toml by hand", name,
                            section);
            }
            lines[i] = std::move(*replaced);
            return join_lines(lines);
        }
    }
    // The table form: [dependencies.fmt] with `version = "..."`.
    const auto table = std::format("{}.{}", section, toml::format_key(name));
    if (const auto range = find_section(lines, table)) {
        for (std::size_t i = range->header + 1; i < range->end; ++i) {
            if (entry_key(lines[i]) == "version") {
                if (auto replaced = replace_string(lines[i], lines[i].find('=') + 1, requirement)) {
                    lines[i] = std::move(*replaced);
                    return join_lines(lines);
                }
            }
        }
    }
    return fail("dependency `{}` was not found in [{}]", name, section);
}

Result<std::string> upsert_dependency(std::string_view manifest, std::string_view section, std::string_view name,
                                      std::string_view inline_value) {
    return reject_table_form(split_lines(manifest), section, name).transform([&](std::vector<std::string> lines) {
        return upsert_lines(std::move(lines), section, name, inline_value);
    });
}

Result<std::string> upsert_entry(std::string_view text, std::string_view section, std::string_view key,
                                 std::string_view inline_value) {
    return upsert_dependency(text, section, key, inline_value);
}

std::optional<std::string> remove_entry(std::string_view text, std::string_view section, std::string_view key) {
    auto lines = split_lines(text);
    if (const auto range = find_section(lines, section)) {
        for (std::size_t i = range->header + 1; i < range->end; ++i) {
            if (entry_key(lines[i]) == key) {
                lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
                return join_lines(lines);
            }
        }
    }
    return std::nullopt;
}

Result<std::string> remove_dependency(std::string_view manifest, std::string_view section, std::string_view name) {
    return reject_table_form(split_lines(manifest), section, name)
        .and_then([&](std::vector<std::string> lines) -> Result<std::string> {
            if (const auto range = find_section(lines, section)) {
                for (std::size_t i = range->header + 1; i < range->end; ++i) {
                    if (entry_key(lines[i]) == name) {
                        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
                        return join_lines(lines);
                    }
                }
            }
            return fail("dependency `{}` was not found in [{}]", name, section);
        });
}

} // namespace cx
