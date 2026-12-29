/**
 * @file diff.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The unified-diff reader and applier.
 */
#include "cx/formats/diff.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <expected>
#include <format>
#include <utility>

namespace cx::diff {
namespace {

/// The text split into lines, without their '\n' (a '\r' stays part of the line).
struct Lines {
    std::vector<std::string> lines;
    bool final_newline = true;
};

Lines split_lines(std::string_view text) {
    Lines out;
    if (text.empty()) {
        return out;
    }
    std::size_t start = 0;
    while (start < text.size()) {
        const auto end = text.find('\n', start);
        if (end == std::string_view::npos) {
            out.lines.emplace_back(text.substr(start));
            out.final_newline = false;
            break;
        }
        out.lines.emplace_back(text.substr(start, end - start));
        start = end + 1;
    }
    return out;
}

std::string join_lines(const Lines& lines) {
    std::string out;
    for (std::size_t i = 0; i < lines.lines.size(); ++i) {
        out += lines.lines[i];
        if (i + 1 < lines.lines.size() || lines.final_newline) {
            out += '\n';
        }
    }
    return out;
}

/// "--- a/x.c\t2026-01-01 ..." -> "a/x.c"; "/dev/null" -> nullopt.
std::optional<std::string> header_path(std::string_view rest) {
    if (const auto tab = rest.find('\t'); tab != std::string_view::npos) {
        rest = rest.substr(0, tab);
    }
    while (!rest.empty() && (rest.back() == '\r' || rest.back() == ' ')) {
        rest.remove_suffix(1);
    }
    if (rest.size() >= 2 && rest.front() == '"' && rest.back() == '"') {
        rest = rest.substr(1, rest.size() - 2); // git quotes unusual names
    }
    if (rest == "/dev/null") {
        return std::nullopt;
    }
    return std::string{rest};
}

/// "12,3" -> (12, 3); "12" -> (12, 1).
std::optional<std::pair<std::size_t, std::size_t>> range(std::string_view text) {
    std::size_t start = 0;
    std::size_t count = 1;
    const auto comma = text.find(',');
    const auto first = text.substr(0, comma);
    if (std::from_chars(first.data(), first.data() + first.size(), start).ec != std::errc{}) {
        return std::nullopt;
    }
    if (comma != std::string_view::npos) {
        const auto second = text.substr(comma + 1);
        auto [ptr, ec] = std::from_chars(second.data(), second.data() + second.size(), count);
        if (ec != std::errc{} || ptr != second.data() + second.size()) {
            return std::nullopt;
        }
    }
    // More lines than any file has: refused here, so the arithmetic on them can't overflow.
    constexpr std::size_t kMaxLine = 1'000'000'000;
    if (start > kMaxLine || count > kMaxLine) {
        return std::nullopt;
    }
    return std::pair{start, count};
}

/// "@@ -1,3 +1,4 @@ context" -> the hunk's ranges.
std::optional<Hunk> hunk_header(std::string_view line) {
    if (!line.starts_with("@@ -")) {
        return std::nullopt;
    }
    const auto plus = line.find(" +", 4);
    const auto end = line.find(" @@", plus == std::string_view::npos ? 4 : plus);
    if (plus == std::string_view::npos || end == std::string_view::npos) {
        return std::nullopt;
    }
    const auto old_range = range(line.substr(4, plus - 4));
    const auto new_range = range(line.substr(plus + 2, end - plus - 2));
    if (!old_range || !new_range) {
        return std::nullopt;
    }
    Hunk hunk;
    hunk.old_start = old_range->first;
    hunk.old_count = old_range->second;
    hunk.new_start = new_range->first;
    hunk.new_count = new_range->second;
    return hunk;
}

/// Whether `lines` matches `expected` starting at `at`.
bool matches(const std::vector<std::string>& lines, std::size_t at, const std::vector<std::string>& expected) {
    if (at + expected.size() > lines.size()) {
        return false;
    }
    return std::equal(expected.begin(), expected.end(), lines.begin() + static_cast<std::ptrdiff_t>(at));
}

/// Whether a relative path stays inside the directory it is relative to.
bool safe_relative(const std::filesystem::path& p) {
    if (p.empty() || p.is_absolute() || p.has_root_name()) {
        return false;
    }
    return std::ranges::none_of(p, [](const std::filesystem::path& part) { return part == ".."; });
}

std::string strip_first(std::string_view path) {
    const auto slash = path.find('/');
    return slash == std::string_view::npos ? std::string{path} : std::string{path.substr(slash + 1)};
}

} // namespace

Result<std::vector<FilePatch>> parse(std::string_view text, std::string_view source) {
    const auto lines = split_lines(text).lines;
    // An error about a line (from 0).
    const auto fail_on = [&]<typename... Args>(std::size_t number, std::string label, std::format_string<Args...> fmt,
                                               Args&&... args) {
        std::size_t start = 0;
        for (std::size_t n = 0; n < number; ++n) {
            start = std::min(text.find('\n', start), text.size() - 1) + 1;
        }
        const auto length = std::min(text.find('\n', start), text.size()) - start;
        return std::unexpected(Error{std::format(fmt, std::forward<Args>(args)...)}.at(
            {.offset = start, .length = length}, std::move(label)));
    };
    std::vector<FilePatch> out;
    bool git_section = false;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        std::string_view line = lines[i];
        if (line.starts_with("diff --git ")) {
            git_section = true;
            continue;
        }
        if (line.starts_with("GIT binary patch") || (line.starts_with("Binary files ") && line.ends_with(" differ"))) {
            return fail_on(i, "binary patch",
                           "`{}` line {}: binary patches are not supported; ship the file as a text diff, or depend on "
                           "a fixed release",
                           source, i + 1);
        }
        if (!line.starts_with("--- ") || i + 1 >= lines.size() || !std::string_view{lines[i + 1]}.starts_with("+++ ")) {
            continue;
        }
        FilePatch file;
        file.old_path = header_path(line.substr(4));
        file.new_path = header_path(std::string_view{lines[i + 1]}.substr(4));
        file.git = git_section;
        git_section = false;
        if (!file.old_path && !file.new_path) {
            return fail_on(i, "no file to change", "`{}` line {}: both sides of the file are /dev/null", source, i + 1);
        }
        i += 2;
        // The hunks, until something that isn't one.
        while (i < lines.size()) {
            auto hunk = hunk_header(lines[i]);
            if (!hunk) {
                if (std::string_view{lines[i]}.starts_with("@@")) {
                    return fail_on(i, "not `@@ -<line>,<count> +<line>,<count> @@`",
                                   "`{}` line {}: malformed hunk header `{}`", source, i + 1, lines[i]);
                }
                break;
            }
            hunk->patch_line = i + 1;
            std::size_t old_seen = 0;
            std::size_t new_seen = 0;
            ++i;
            while (i < lines.size() && (old_seen < hunk->old_count || new_seen < hunk->new_count)) {
                std::string_view body = lines[i];
                // Some editors strip the space of an empty context line.
                const char kind = body.empty() ? ' ' : body.front();
                const auto rest = body.empty() ? std::string_view{} : body.substr(1);
                if (kind == ' ') {
                    ++old_seen;
                    ++new_seen;
                } else if (kind == '-') {
                    ++old_seen;
                } else if (kind == '+') {
                    ++new_seen;
                } else if (kind == '\\') {
                    ++i; // a "No newline" marker between lines
                    continue;
                } else {
                    return fail_on(i, "not a line of the hunk",
                                   "`{}` line {}: the hunk at line {} ends early: expected {} old and {} new lines",
                                   source, i + 1, hunk->patch_line, hunk->old_count, hunk->new_count);
                }
                hunk->lines.push_back({kind, std::string{rest}});
                ++i;
                // "\ No newline at end of file" belongs to the line before it.
                if (i < lines.size() && std::string_view{lines[i]}.starts_with("\\")) {
                    if (kind != '+') {
                        hunk->old_no_newline = true;
                    }
                    if (kind != '-') {
                        hunk->new_no_newline = true;
                    }
                    ++i;
                }
            }
            if (old_seen != hunk->old_count || new_seen != hunk->new_count) {
                return fail_on(hunk->patch_line - 1, "this hunk is too short",
                               "`{}`: the hunk at line {} is cut off: expected {} old and {} new lines", source,
                               hunk->patch_line, hunk->old_count, hunk->new_count);
            }
            file.hunks.push_back(std::move(*hunk));
        }
        --i; // the loop's ++i looks at the line that ended the hunks
        out.push_back(std::move(file));
    }
    if (out.empty()) {
        return fail("`{}` is not a unified diff (no `---`/`+++` file headers); write it with `git diff` or `diff -u`",
                    source);
    }
    return out;
}

Result<std::optional<std::string>> apply(const FilePatch& patch, const std::optional<std::string>& original,
                                         std::string_view name) {
    if (!patch.old_path && original) {
        return fail("`{}` already exists, but the patch creates it", name);
    }
    if (patch.old_path && !original) {
        return fail("`{}` doesn't exist, but the patch changes it", name);
    }
    Lines file = split_lines(original.value_or(""));
    if (!original) {
        file.final_newline = true;
    }
    std::size_t floor = 0;    // hunks apply in order and don't overlap
    std::ptrdiff_t delta = 0; // how far earlier hunks moved the lines after them
    for (std::size_t h = 0; h < patch.hunks.size(); ++h) {
        const auto& hunk = patch.hunks[h];
        std::vector<std::string> expected;
        std::vector<std::string> replacement;
        for (const auto& line : hunk.lines) {
            if (line.kind != '+') {
                expected.push_back(line.text);
            }
            if (line.kind != '-') {
                replacement.push_back(line.text);
            }
        }
        // `-0,0` puts the lines after line 0; otherwise old_start counts from 1.
        const auto wanted_signed =
            static_cast<std::ptrdiff_t>(hunk.old_count == 0 ? hunk.old_start : hunk.old_start - 1) + delta;
        const auto size = file.lines.size();
        const auto wanted = static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(
            wanted_signed, static_cast<std::ptrdiff_t>(floor), static_cast<std::ptrdiff_t>(size)));
        // Exactly where it says, else the nearest place where the context matches.
        std::optional<std::size_t> found;
        for (std::size_t distance = 0; !found && distance <= size; ++distance) {
            for (const auto at : {wanted + distance, wanted >= distance ? wanted - distance : size + 1}) {
                if (at >= floor && at <= size && matches(file.lines, at, expected)) {
                    found = at;
                    break;
                }
            }
        }
        if (!found) {
            return fail("hunk #{} of `{}` (patch line {}) doesn't apply: its context doesn't match the file around "
                        "line {}",
                        h + 1, name, hunk.patch_line, wanted + 1);
        }
        const bool at_end = *found + expected.size() == size;
        if (hunk.old_no_newline && (!at_end || file.final_newline)) {
            return fail("hunk #{} of `{}` (patch line {}) doesn't apply: it expects the file to end without a newline",
                        h + 1, name, hunk.patch_line);
        }
        file.lines.erase(file.lines.begin() + static_cast<std::ptrdiff_t>(*found),
                         file.lines.begin() + static_cast<std::ptrdiff_t>(*found + expected.size()));
        file.lines.insert(file.lines.begin() + static_cast<std::ptrdiff_t>(*found), replacement.begin(),
                          replacement.end());
        if (at_end) {
            file.final_newline = !hunk.new_no_newline;
        }
        floor = *found + replacement.size();
        delta = static_cast<std::ptrdiff_t>(*found) -
                static_cast<std::ptrdiff_t>(hunk.old_count == 0 ? hunk.old_start : hunk.old_start - 1) +
                static_cast<std::ptrdiff_t>(replacement.size()) - static_cast<std::ptrdiff_t>(expected.size());
    }
    if (!patch.new_path) {
        if (!file.lines.empty()) {
            return fail("the patch deletes `{}`, but the file has lines the patch doesn't remove", name);
        }
        return std::optional<std::string>{};
    }
    return std::optional{join_lines(file)};
}

Result<std::string> target_path(const FilePatch& patch, const std::filesystem::path& root) {
    const auto& written = patch.new_path ? *patch.new_path : *patch.old_path;
    std::string relative;
    if (patch.git) {
        relative = strip_first(written); // "b/src/x.c"
    } else {
        // `diff -u old/x.c new/x.c` names files below their tree's directory; `diff -u x.c x.c.new` doesn't.
        const auto& existing = patch.old_path ? *patch.old_path : written;
        relative = strip_first(written);
        if (written.find('/') == std::string::npos ||
            (!fs::exists(root / strip_first(existing)) && fs::exists(root / existing))) {
            relative = patch.old_path ? existing : written;
        }
    }
    const std::filesystem::path p{relative};
    if (!safe_relative(p)) {
        return fail("the patch names `{}`, which is outside the package", written);
    }
    return p.lexically_normal().generic_string();
}

Result<void> apply_to(const std::vector<FilePatch>& patches, const std::filesystem::path& root,
                      std::string_view source) {
    for (const auto& patch : patches) {
        auto target = target_path(patch, root);
        if (!target) {
            return std::unexpected(std::move(target).error().with_context(std::format("`{}`", source)));
        }
        // A rename: the old file's text is the starting point.
        std::string from = *target;
        if (patch.old_path && patch.new_path && *patch.old_path != *patch.new_path) {
            FilePatch old_side = patch;
            old_side.new_path = old_side.old_path;
            auto old_target = target_path(old_side, root);
            if (!old_target) {
                return std::unexpected(std::move(old_target).error().with_context(std::format("`{}`", source)));
            }
            from = *old_target;
        }
        const auto file = root / from;
        std::optional<std::string> original;
        if (fs::is_regular_file(file)) {
            auto text = fs::read_file(file);
            if (!text) {
                return forward_error(text);
            }
            original = std::move(*text);
        }
        auto patched = apply(patch, original, from);
        if (!patched) {
            return std::unexpected(std::move(patched).error().with_context(std::format("`{}`", source)));
        }
        if (from != *target) {
            if (auto removed = fs::remove_file(file); !removed) {
                return forward_error(removed);
            }
        }
        if (!*patched) {
            if (auto removed = fs::remove_file(root / *target); !removed) {
                return forward_error(removed);
            }
            continue;
        }
        if (auto written = fs::write_file(root / *target, **patched); !written) {
            return forward_error(written);
        }
    }
    return {};
}

} // namespace cx::diff
