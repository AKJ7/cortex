/**
 * @file manpages.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Man pages (`cx completions man <DIR>`), written as roff from the command table.
 *
 * Like the completion scripts, the pages come from the declarations in `cli/args`: every
 * command, subcommand, argument and option is in them without extra work. A page's
 * DESCRIPTION is the command's summary and long description, and each option has its help and
 * details (`cli/command_docs`, `args::Option::details`), as `--help` and the book's commands
 * reference show them; links become their text, and every page names the book.
 */
#pragma once

#include "cx/cli/args.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cx::manpages {

/** @brief Where the pages send readers for more than the command table says. */
inline constexpr std::string_view kBookUrl = "https://akj7.github.io/cortex/";

/** @brief One man page: its file name (`cx-build.1`) and its roff text. */
struct Page {
    std::string file;
    std::string text;
};

/**
 * @brief Escapes text for roff, and turns its `backticks` into bold text.
 *
 * Backslashes become `\e` and hyphens `\-` (so they print as ASCII hyphens and can be
 * searched for); a line that would start with `.` or `'` is protected with `\&`, so it is
 * never read as a request.
 *
 * @param text The text, as the command table writes it
 * @return The roff text
 */
std::string escape(std::string_view text);

/**
 * @brief The page of one command or subcommand.
 *
 * @param command The command; a subcommand as args::subcommand_named() gives it (`cache gc`,
 *                with the options it shares with its parent)
 * @param version cx's version, for the page's footer
 * @return The page, named after the command (`cx-cache-gc.1`)
 */
Page page(const args::Command& command, std::string_view version);

/**
 * @brief Every page: `cx.1` with the global options and the list of commands, then one per
 *        command and subcommand.
 *
 * The output depends only on its arguments, so it is deterministic.
 *
 * @param commands The command table, in the order `cx --help` lists it
 * @param globals The options cx accepts before the command
 * @param version cx's version
 * @return The pages, `cx.1` first
 */
std::vector<Page> pages(std::span<const args::Command> commands, const args::Command& globals,
                        std::string_view version);

} // namespace cx::manpages
