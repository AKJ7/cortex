/**
 * @file term.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Cargo-style status output, colors and terminal detection.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <format>
#include <string>
#include <string_view>

namespace cx::term {

/// `--color`: auto (default) enables colors only for streams that are color-capable terminals.
enum class ColorMode { Auto, Always, Never };

Result<ColorMode> parse_color_mode(std::string_view text);
void set_color_mode(ColorMode mode);
ColorMode color_mode();

enum class Stream { Out, Err };

/// Whether output written to `stream` should contain ANSI colors. In auto mode:
///   NO_COLOR set              -> no colors (https://no-color.org)
///   CLICOLOR_FORCE/FORCE_COLOR set (and not "0") -> colors, even when piped
///   TERM=dumb                 -> no colors
///   otherwise                 -> colors when the stream is a terminal
bool colors_enabled(Stream stream = Stream::Err);

/// Whether `stream` is an interactive terminal that can show a progress bar
/// (not TERM=dumb), regardless of colors.
bool is_interactive(Stream stream);

/// Semantic styles, so call sites say what text *is* rather than which color it gets.
enum class Style {
    Header,      // section headings and status verbs: bold green
    Literal,     // commands and flags the user can type: bold cyan
    Placeholder, // <NAME> in usage text: cyan
    Warning,     // bold yellow
    Error,       // bold red
    Note,        // bold cyan
    Bold,
    Dim,         // secondary details
};

/// `text` wrapped in the style's escape codes, or unchanged when colors are off for `stream`.
std::string paint(std::string_view text, Style style, Stream stream);

/// `text` padded with spaces to `width` visible columns, then painted. (Padding
/// must be applied to the plain text: escape codes would break std::format's widths.)
std::string paint_padded(std::string_view text, std::size_t width, Style style, Stream stream);

/// Whether standard input is a terminal (to decide whether to prompt).
bool stdin_is_terminal();

/// Quiet mode suppresses status lines (errors are still printed).
void set_quiet(bool quiet);
bool quiet();

void set_verbose(bool verbose);
bool verbose();

/// Cargo-style right-aligned, green status line: "   Compiling foo v0.1.0".
void status(std::string_view verb, std::string_view message);

/**
 * @brief Shows a status line that the next call replaces, on an interactive stderr only.
 *
 * @param verb The status verb, as for `status`
 * @param message The rest of the line
 * @return Whether anything was shown (false when quiet or not on a terminal)
 */
bool progress(std::string_view verb, std::string_view message);

/** Clears a line shown by `progress`. */
void clear_progress();

/**
 * @brief Clears the terminal and moves the cursor home (`cx watch`), when stderr is one.
 *
 * Both streams go to the same screen, so this clears what the commands printed too.
 */
void clear_screen();

void warn(std::string_view message);

/**
 * @brief How many warnings `warn` has printed in this process.
 *
 * Lets tests check that something produced no warning.
 *
 * @return The count so far
 */
std::size_t warning_count();
/// Prints `note: <message>` (suppressed by --quiet).
void note(std::string_view message);
/// Prints `error: <message>`; lines of the message starting with "note:" get a highlighted label.
void error(std::string_view message);

template <typename... Args>
    requires(sizeof...(Args) > 0)
void status(std::string_view verb, std::format_string<Args...> fmt, Args&&... args) {
    status(verb, std::string_view{std::format(fmt, std::forward<Args>(args)...)});
}

} // namespace cx::term
