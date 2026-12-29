/**
 * @file markup.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The Markdown subset of the command table's long texts, and its terminal and Markdown forms.
 *
 * Commands' descriptions and options' details are written once, in a small Markdown subset, and
 * shown by `--help` (as wrapped text), the man pages (as roff, in `cli/manpages`) and the
 * commands reference (as Markdown). The subset:
 *
 * - paragraphs, separated by blank lines;
 * - list items starting with `- `, continued by lines indented two spaces;
 * - fenced code blocks (three backticks, optionally with a language), printed as they are;
 * - headings written `### Title`, one level below the command's own heading;
 * - inline `code`, `**bold**` and `[links](page.md#anchor)`, whose targets are relative to
 *   `docs/src/reference/` (outside Markdown, a link is its text).
 */
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace cx::markup {

/** @brief One block of a long text. */
struct Block {
    /** @brief What a block is. */
    enum class Kind { Paragraph, Item, Code, Heading };
    Kind kind = Kind::Paragraph;
    /** The text: a paragraph's or item's lines joined by spaces, a code block's lines, a heading's title. */
    std::string text;
};

/**
 * @brief Splits a long text into blocks.
 *
 * @param text The text, in the subset described in this file
 * @return The blocks, in order
 */
std::vector<Block> parse(std::string_view text);

/**
 * @brief Inline Markdown as plain text: links become their text and `**` disappears; code spans keep
 *        their backticks, as the short help texts write them.
 *
 * @param text One paragraph's text
 * @return The text without link targets or emphasis
 */
std::string plain(std::string_view text);

/**
 * @brief Wraps plain text at word boundaries, never inside a code span.
 *
 * @param text The text
 * @param width The longest line, prefixes included
 * @param first The prefix of the first line
 * @param rest The prefix of the other lines
 * @return The wrapped lines, each ending with a newline
 */
std::string wrap(std::string_view text, std::size_t width, std::string_view first, std::string_view rest);

/**
 * @brief A long text for the terminal: wrapped paragraphs and items, indented code, headings.
 *
 * @param text The text
 * @param width The longest line of wrapped text
 * @param indent The prefix of every line
 * @return The text, ending with a newline, or empty for an empty text
 */
std::string terminal(std::string_view text, std::size_t width, std::string_view indent = {});

/**
 * @brief A long text as Markdown below a heading of `level`: its `###` headings move to `level + 1`.
 *
 * @param text The text
 * @param level The level of the command's heading (2 for `## cx build`)
 * @return The text, ending with a newline, or empty for an empty text
 */
std::string markdown(std::string_view text, int level);

/**
 * @brief A one-line help text for a Markdown page: outside code spans, `<` and `>` become entities,
 *        `@` and `\` are escaped with a backslash.
 *
 * Short help texts write placeholders bare (`target/<TRIPLE>/`, `NAME[@REQ]`), which a Markdown
 * renderer would read as HTML tags, and Doxygen (which builds the book) as commands.
 *
 * @param text The text
 * @return The text, safe in Markdown
 */
std::string escape_html(std::string_view text);

/**
 * @brief An option's help followed by its details, as one sentence sequence.
 *
 * @param help The short help (`Build with the given profile`)
 * @param details The details, or empty
 * @return `help` alone, or `help. details` (no second period when `help` ends with one)
 */
std::string joined(std::string_view help, std::string_view details);

} // namespace cx::markup
