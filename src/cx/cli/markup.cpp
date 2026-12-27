/**
 * @file markup.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Parsing and rendering the Markdown subset of the command table's long texts.
 */
#include "cx/cli/markup.hpp"

#include "cx/support/term.hpp"

#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace cx::markup {

namespace {

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    for (const auto part : text | std::views::split('\n')) {
        out.emplace_back(part.begin(), part.end());
    }
    return out;
}

/** The words of plain text; a code span with spaces stays one word, so a line never breaks inside it. */
std::vector<std::string> words(std::string_view text) {
    std::vector<std::string> out;
    std::string word;
    bool in_code = false;
    for (const char c : text) {
        if (c == '`') {
            in_code = !in_code;
        }
        if (c == ' ' && !in_code) {
            if (!word.empty()) {
                out.push_back(std::move(word));
                word.clear();
            }
            continue;
        }
        word += c;
    }
    if (!word.empty()) {
        out.push_back(std::move(word));
    }
    return out;
}

} // namespace

std::vector<Block> parse(std::string_view text) {
    std::vector<Block> out;
    // The block that following lines continue: a paragraph or an item (never a code block or heading).
    std::optional<std::size_t> open;
    bool in_code = false;
    for (const auto line : lines_of(text)) {
        const auto stripped = trim(line);
        if (in_code) {
            if (stripped.starts_with("```")) {
                in_code = false;
                continue;
            }
            auto& code = out.back().text;
            code += (code.empty() ? "" : "\n") + std::string{line};
            continue;
        }
        if (stripped.starts_with("```")) {
            out.push_back({.kind = Block::Kind::Code, .text = {}});
            in_code = true;
            open.reset();
            continue;
        }
        if (stripped.empty()) {
            open.reset();
            continue;
        }
        if (line.starts_with("### ")) {
            out.push_back({.kind = Block::Kind::Heading, .text = std::string{trim(line.substr(4))}});
            open.reset();
            continue;
        }
        if (line.starts_with("- ")) {
            out.push_back({.kind = Block::Kind::Item, .text = std::string{trim(line.substr(2))}});
            open = out.size() - 1;
            continue;
        }
        if (open) {
            out[*open].text += " " + std::string{stripped};
            continue;
        }
        out.push_back({.kind = Block::Kind::Paragraph, .text = std::string{stripped}});
        open = out.size() - 1;
    }
    return out;
}

std::string plain(std::string_view text) {
    std::string out;
    bool in_code = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '`') {
            in_code = !in_code;
            out += c;
            continue;
        }
        if (in_code) {
            out += c;
            continue;
        }
        if (c == '*' && i + 1 < text.size() && text[i + 1] == '*') {
            ++i;
            continue;
        }
        if (c == '[') {
            // `[text](target)`: the text may hold code spans, the target never does.
            const auto close = text.find(']', i + 1);
            if (close != std::string_view::npos && close + 1 < text.size() && text[close + 1] == '(') {
                const auto end = text.find(')', close + 2);
                if (end != std::string_view::npos) {
                    out += plain(text.substr(i + 1, close - i - 1));
                    i = end;
                    continue;
                }
            }
        }
        out += c;
    }
    return out;
}

std::string wrap(std::string_view text, std::size_t width, std::string_view first, std::string_view rest) {
    std::string out;
    std::string line{first};
    bool empty = true;
    for (const auto& word : words(text)) {
        if (!empty && line.size() + 1 + word.size() > width) {
            out += line + "\n";
            line = rest;
            empty = true;
        }
        line += (empty ? "" : " ") + word;
        empty = false;
    }
    if (!empty) {
        out += line + "\n";
    }
    return out;
}

std::string terminal(std::string_view text, std::size_t width, std::string_view indent) {
    std::string out;
    const std::string prefix{indent};
    std::optional<Block::Kind> previous;
    for (const auto& block : parse(text)) {
        // Items of one list stay together; everything else is separated by a blank line.
        if (previous && !(block.kind == Block::Kind::Item && *previous == Block::Kind::Item)) {
            out += "\n";
        }
        previous = block.kind;
        switch (block.kind) {
        case Block::Kind::Paragraph: out += wrap(plain(block.text), width, prefix, prefix); break;
        case Block::Kind::Item: out += wrap(plain(block.text), width, prefix + "- ", prefix + "  "); break;
        case Block::Kind::Heading:
            out += prefix + term::paint(block.text, term::Style::Header, term::Stream::Out) + "\n";
            break;
        case Block::Kind::Code:
            for (const auto line : lines_of(block.text)) {
                out += line.empty() ? "\n" : prefix + "    " + std::string{line} + "\n";
            }
            break;
        }
    }
    return out;
}

std::string markdown(std::string_view text, int level) {
    std::string out;
    bool in_code = false;
    while (!text.empty() && (text.front() == '\n' || text.back() == '\n')) {
        text = text.front() == '\n' ? text.substr(1) : text.substr(0, text.size() - 1);
    }
    for (const auto line : lines_of(text)) {
        if (trim(line).starts_with("```")) {
            in_code = !in_code;
        }
        if (!in_code && line.starts_with("### ")) {
            out += std::string(static_cast<std::size_t>(level + 1), '#') + std::string{line.substr(3)} + "\n";
            continue;
        }
        out += std::string{line} + "\n";
    }
    return out == "\n" ? std::string{} : out;
}

std::string escape_html(std::string_view text) {
    std::string out;
    bool in_code = false;
    for (const char c : text) {
        if (c == '`') {
            in_code = !in_code;
        }
        if (!in_code && c == '<') {
            out += "&lt;";
        } else if (!in_code && c == '>') {
            out += "&gt;";
        } else if (!in_code && (c == '@' || c == '\\')) {
            // A backslash escape, which both Doxygen and CommonMark read as the character itself.
            out += '\\';
            out += c;
        } else {
            out += c;
        }
    }
    return out;
}

std::string joined(std::string_view help, std::string_view details) {
    if (details.empty()) {
        return std::string{help};
    }
    // Help texts are sentence fragments without a period: `Use colors (default: auto). Details`.
    const bool ends = !help.empty() && (help.back() == '.' || help.back() == ':');
    return std::format("{}{} {}", help, ends ? "" : ".", details);
}

} // namespace cx::markup
