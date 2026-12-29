/**
 * @file yaml.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The YAML subset reader: lines with their indentation, read by recursive descent.
 */
#include "cx/formats/yaml.hpp"

#include "cx/formats/limits.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cx::yaml {
namespace {

struct Line {
    std::size_t indent = 0;
    std::string_view content; // without indentation, comment and trailing spaces; empty for a blank line
    std::string_view raw;
    std::size_t number = 0;
};

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r");
    return first == std::string_view::npos ? std::string_view{}
                                           : s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

/// Where the quoted scalar at the start of `s` ends (past its closing quote); npos when it doesn't.
std::size_t quoted_end(std::string_view s) {
    const char quote = s.front();
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (quote == '"' && s[i] == '\\') {
            ++i;
        } else if (s[i] == quote) {
            if (quote == '\'' && i + 1 < s.size() && s[i + 1] == '\'') {
                ++i; // '' is a quote
            } else {
                return i + 1;
            }
        }
    }
    return std::string_view::npos;
}

/// `s` without a trailing comment: a `#` at the start or after a space, outside quotes.
std::string_view without_comment(std::string_view s) {
    bool scalar_start = true; // quotes only quote where a scalar starts
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
            return s.substr(0, i);
        }
        if (scalar_start && (s[i] == '"' || s[i] == '\'') && (i == 0 || std::string_view{" [{,"}.contains(s[i - 1]))) {
            const auto end = quoted_end(s.substr(i));
            if (end == std::string_view::npos) {
                return s; // goes on in the next line
            }
            i += end - 1;
            scalar_start = false;
        } else if (s[i] != ' ') {
            scalar_start = s[i] == '[' || s[i] == '{' || s[i] == ',' || s[i] == ':' || s[i] == '-';
        }
    }
    return s;
}

void append_utf8(std::string& out, std::uint32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0U | (c >> 6U));
        out += static_cast<char>(0x80U | (c & 0x3FU));
    } else {
        out += static_cast<char>(0xE0U | (c >> 12U));
        out += static_cast<char>(0x80U | ((c >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (c & 0x3FU));
    }
}

/// The text of a complete quoted scalar.
std::optional<std::string> unquote(std::string_view s) {
    const bool twice = s.front() == '"';
    s = s.substr(1, s.size() - 2);
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (!twice) {
            out += s[i];
            i += s[i] == '\'' ? 1U : 0U;
            continue;
        }
        if (s[i] != '\\') {
            out += s[i];
            continue;
        }
        if (++i == s.size()) {
            return std::nullopt;
        }
        switch (s[i]) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case '0': out += '\0'; break;
        case '"':
        case '\\':
        case '/':
        case ' ': out += s[i]; break;
        case 'x':
        case 'u': {
            const std::size_t digits = s[i] == 'x' ? 2 : 4;
            if (i + digits >= s.size()) {
                return std::nullopt;
            }
            std::uint32_t value = 0;
            for (std::size_t k = 0; k < digits; ++k) {
                const char c = s[++i];
                const auto digit = c >= '0' && c <= '9'   ? c - '0'
                                   : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                   : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                          : -1;
                if (digit < 0) {
                    return std::nullopt;
                }
                value = value * 16 + static_cast<std::uint32_t>(digit);
            }
            append_utf8(out, value);
            break;
        }
        default: return std::nullopt;
        }
    }
    return out;
}

/// Where a mapping's key ends (the `:` before a space or the end), or nullopt when `s` isn't `key: ...`.
std::optional<std::size_t> key_end(std::string_view s) {
    std::size_t i = 0;
    if (!s.empty() && (s.front() == '"' || s.front() == '\'')) {
        i = quoted_end(s);
        if (i == std::string_view::npos) {
            return std::nullopt;
        }
        while (i < s.size() && s[i] == ' ') {
            ++i;
        }
        return i < s.size() && s[i] == ':' && (i + 1 == s.size() || s[i + 1] == ' ') ? std::optional{i} : std::nullopt;
    }
    if (!s.empty() && (s.front() == '[' || s.front() == '{')) {
        return std::nullopt;
    }
    for (; i < s.size(); ++i) {
        if (s[i] == ':' && (i + 1 == s.size() || s[i + 1] == ' ')) {
            return i;
        }
    }
    return std::nullopt;
}

bool is_item(std::string_view s) { return s == "-" || s.starts_with("- "); }

class Parser {
public:
    explicit Parser(std::string_view text) {
        std::size_t number = 0;
        while (!text.empty()) {
            const auto end = std::min(text.find('\n'), text.size());
            const auto raw = text.substr(0, end);
            text.remove_prefix(std::min(end + 1, text.size()));
            const auto indent = std::min(raw.find_first_not_of(' '), raw.size());
            lines_.push_back({indent, trim(without_comment(raw.substr(indent))), raw, ++number});
        }
    }

    Result<json::Value> document() {
        skip_blank();
        if (at_end()) {
            return json::Value{};
        }
        if (line().content == "---") {
            ++pos_;
            skip_blank();
            if (at_end()) {
                return json::Value{};
            }
        }
        return block(line().indent, 0).and_then([&](json::Value value) -> Result<json::Value> {
            skip_blank();
            if (!at_end()) {
                return line().content == "---" ? error("several documents in one file aren't supported")
                                               : error("unexpected indentation");
            }
            return value;
        });
    }

private:
    [[nodiscard]] bool at_end() const { return pos_ >= lines_.size(); }
    [[nodiscard]] Line& line() { return lines_[pos_]; }
    void skip_blank() {
        while (!at_end() && line().content.empty()) {
            ++pos_;
        }
    }
    [[nodiscard]] std::unexpected<Error> error(std::string_view what) const {
        const auto number = lines_.empty() ? 1 : lines_[std::min(pos_, lines_.size() - 1)].number;
        return fail("line {}: {}", number, what);
    }

    /// The value that starts at the current line, whose items or keys are at `indent`.
    Result<json::Value> block(std::size_t indent, std::size_t depth) {
        if (depth > archive::kMaxNesting) {
            return error(std::format("nested more than {} levels deep", archive::kMaxNesting));
        }
        if (line().content.starts_with('\t')) {
            return error("tabs can't be used for indentation");
        }
        if (is_item(line().content)) {
            return sequence(indent, depth);
        }
        if (key_end(line().content)) {
            return mapping(indent, depth);
        }
        const auto text = line().content;
        ++pos_;
        return scalar(text, indent, depth);
    }

    Result<json::Value> sequence(std::size_t indent, std::size_t depth) {
        json::Array items;
        for (skip_blank(); !at_end() && line().indent == indent && is_item(line().content); skip_blank()) {
            auto& current = line();
            const auto rest = std::min(current.content.find_first_not_of(' ', 1), current.content.size());
            // What follows the dash is a line of its own, indented as far as it is written.
            current.indent += rest;
            current.content.remove_prefix(rest);
            auto item = current.content.empty() ? nested(indent + 1, depth) : block(current.indent, depth + 1);
            if (!item) {
                return item;
            }
            items.push_back(std::move(*item));
        }
        return json::Value{std::move(items)};
    }

    Result<json::Value> mapping(std::size_t indent, std::size_t depth) {
        json::Object members;
        for (skip_blank(); !at_end() && line().indent == indent; skip_blank()) {
            const auto content = line().content;
            const auto end = key_end(content);
            if (!end) {
                break; // document() reports it
            }
            auto key_text = trim(content.substr(0, *end));
            std::string key{key_text};
            if (key_text.starts_with('"') || key_text.starts_with('\'')) {
                auto unquoted = unquote(key_text);
                if (!unquoted) {
                    return error("invalid escape in a quoted key");
                }
                key = std::move(*unquoted);
            } else if (key_text.empty() || key_text.starts_with('&') || key_text.starts_with('*') ||
                       key_text.starts_with('!') || key_text.starts_with('?') || key_text == "<<") {
                return error("only plain and quoted keys are supported");
            }
            const auto rest = trim(content.substr(*end + 1));
            Result<json::Value> value = json::Value{};
            if (rest.empty()) {
                ++pos_;
                skip_blank();
                // `key:` with a sequence below it, which may be at the key's own indentation.
                if (!at_end() && line().indent == indent && is_item(line().content)) {
                    value = sequence(indent, depth + 1);
                } else if (!at_end() && line().indent > indent) {
                    value = block(line().indent, depth + 1);
                }
            } else {
                ++pos_;
                value = scalar(rest, indent, depth + 1);
            }
            if (!value) {
                return value;
            }
            members.emplace_back(std::move(key), std::move(*value));
        }
        return json::Value{std::move(members)};
    }

    /// The block below a lone dash, or null when nothing is indented below it.
    Result<json::Value> nested(std::size_t least, std::size_t depth) {
        ++pos_;
        skip_blank();
        if (at_end() || line().indent < least) {
            return json::Value{};
        }
        return block(line().indent, depth + 1);
    }

    /// A scalar or flow collection that starts with `text`; following lines indented deeper than
    /// `indent` continue it. The current line is the one after it.
    Result<json::Value> scalar(std::string_view text, std::size_t indent, std::size_t depth) {
        const auto here = [&](std::string_view what) -> std::unexpected<Error> {
            return fail("line {}: {}", lines_[pos_ - 1].number, what);
        };
        switch (text.front()) {
        case '|':
        case '>': return literal(text, indent);
        case '&':
        case '*':
        case '!': return here("anchors, aliases and tags aren't supported");
        case '%':
        case '@':
        case '`': return here("a plain value can't start with this character; quote it");
        case '[':
        case '{': {
            auto rest = text;
            return flow(rest, depth).and_then([&](json::Value value) -> Result<json::Value> {
                if (!trim(rest).empty()) {
                    return here("unexpected text after a `[...]` or `{...}`");
                }
                return value;
            });
        }
        case '"':
        case '\'': {
            std::string joined{text};
            while (quoted_end(joined) == std::string_view::npos) {
                if (at_end()) {
                    return here("a quoted value isn't closed");
                }
                // The raw line: what looks like a comment is inside the quotes.
                joined += ' ';
                joined += trim(line().raw);
                ++pos_;
            }
            const auto end = quoted_end(joined);
            if (const auto after = trim(std::string_view{joined}.substr(end));
                !after.empty() && !after.starts_with('#')) {
                return here("unexpected text after a quoted value");
            }
            auto value = unquote(std::string_view{joined}.substr(0, end));
            return value ? Result<json::Value>{json::Value{std::move(*value)}}
                         : here("invalid escape in a quoted value");
        }
        default: break;
        }
        std::string joined{text};
        while (!at_end() && !line().content.empty() && line().indent > indent) {
            if (key_end(line().content)) {
                return error("a value can't have keys below it");
            }
            joined += ' ';
            joined += line().content;
            ++pos_;
        }
        return joined == "~" || joined == "null" ? json::Value{} : json::Value{std::move(joined)};
    }

    /// A `|` (lines kept) or `>` (lines joined) scalar.
    Result<json::Value> literal(std::string_view header, std::size_t indent) {
        const bool folded = header.front() == '>';
        const bool strip = header.contains('-');
        std::string out;
        std::optional<std::size_t> base;
        for (; !at_end(); ++pos_) {
            const auto raw = line().raw;
            const bool blank = trim(raw).empty();
            const auto start = std::min(raw.find_first_not_of(' '), raw.size());
            if (!blank && start <= indent) {
                break;
            }
            if (!blank && !base) {
                base = start;
            }
            auto text = blank ? std::string_view{} : raw.substr(std::min(*base, start));
            if (text.ends_with('\r')) {
                text.remove_suffix(1);
            }
            out += text;
            out += folded && !blank ? ' ' : '\n';
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) {
            out.pop_back();
        }
        if (!strip && !out.empty()) {
            out += '\n';
        }
        return json::Value{std::move(out)};
    }

    /// A value of a flow collection at the start of `rest`, which then starts after it.
    Result<json::Value> flow(std::string_view& rest, std::size_t depth) {
        const auto here = [&](std::string_view what) -> std::unexpected<Error> {
            return fail("line {}: {}", lines_[pos_ - 1].number, what);
        };
        if (depth > archive::kMaxNesting) {
            return here(std::format("nested more than {} levels deep", archive::kMaxNesting));
        }
        rest = trim(rest);
        if (rest.empty()) {
            return here("a `[...]` or `{...}` must be closed on the same line");
        }
        if (rest.front() == '"' || rest.front() == '\'') {
            const auto end = quoted_end(rest);
            auto value = end == std::string_view::npos ? std::nullopt : unquote(rest.substr(0, end));
            if (!value) {
                return here("invalid quoted value");
            }
            rest.remove_prefix(end);
            return json::Value{std::move(*value)};
        }
        if (rest.front() != '[' && rest.front() != '{') {
            std::size_t end = 0;
            while (end < rest.size() && !std::string_view{",[]{}"}.contains(rest[end]) &&
                   !(rest[end] == ':' && (end + 1 == rest.size() || rest[end + 1] == ' '))) {
                ++end;
            }
            const auto text = trim(rest.substr(0, end));
            if (text.empty() || text.starts_with('&') || text.starts_with('*') || text.starts_with('!')) {
                return here("expected a value");
            }
            rest.remove_prefix(end);
            return text == "~" || text == "null" ? json::Value{} : json::Value{std::string{text}};
        }
        const bool object = rest.front() == '{';
        const char close = object ? '}' : ']';
        rest = trim(rest.substr(1));
        json::Array items;
        json::Object members;
        while (!rest.starts_with(close)) {
            auto item = flow(rest, depth + 1);
            if (!item) {
                return item;
            }
            rest = trim(rest);
            if (object) {
                const auto* key = item->as_string();
                if (key == nullptr || !rest.starts_with(':')) {
                    return here("expected `key: value` in `{...}`");
                }
                rest = trim(rest.substr(1));
                auto value = flow(rest, depth + 1);
                if (!value) {
                    return value;
                }
                members.emplace_back(*key, std::move(*value));
                rest = trim(rest);
            } else {
                items.push_back(std::move(*item));
            }
            if (rest.starts_with(',')) {
                rest = trim(rest.substr(1));
            } else if (!rest.starts_with(close)) {
                return here("a `[...]` or `{...}` must be closed on the same line");
            }
        }
        rest.remove_prefix(1);
        return object ? json::Value{std::move(members)} : json::Value{std::move(items)};
    }

    std::vector<Line> lines_;
    std::size_t pos_ = 0;
};

} // namespace

Result<json::Value> parse(std::string_view text) { return Parser{text}.document(); }

} // namespace cx::yaml
