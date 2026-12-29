/**
 * @file diagnostic.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Printing an `Error` with the lines of the file it is about.
 *
 * The drawing is miette's; the `error: ...` line above it stays cx's own, so its text is the same with
 * and without a source. Only this module uses miette: the rest of cx works with `Error`.
 */
#pragma once

#include "cx/support/error.hpp"

#include <string>

namespace cx::diagnostic {

/**
 * @brief Draws the source an error is about, for stderr.
 *
 * Colors follow `--color` and the environment as all of cx's output does; whether box drawing
 * characters are used depends on the terminal. With `NO_GRAPHICS=1` it is text for screen readers.
 *
 * @param error The error
 * @return The drawing, ending in a newline; empty without a place and a source, or when the lines are
 *         too long to be readable (minified files)
 */
std::string render_source(const Error& error);

/**
 * @brief Prints `error: <message>` to stderr, and the source below it when the error has one.
 *
 * @param error The error
 */
void print(const Error& error);

} // namespace cx::diagnostic
