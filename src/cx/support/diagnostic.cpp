/**
 * @file diagnostic.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Printing an `Error` with the lines of the file it is about.
 */
#include "cx/support/diagnostic.hpp"

#include "cx/support/term.hpp"

#include <miette/miette.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::diagnostic {
namespace {

/// Lines longer than this are not worth showing: a minified file would fill the screen.
constexpr std::size_t kMaxLine = 400;

/// The file may come from a dependency: its control characters must not reach the terminal.
/// Replaced one by one, so that the span stays right.
std::string printable(std::string text) {
    std::ranges::replace_if(
        text,
        [](char c) {
            const auto byte = static_cast<unsigned char>(c);
            return (byte < 0x20 && c != '\n' && c != '\r' && c != '\t') || byte == 0x7F;
        },
        '?');
    return text;
}

/// The span without all lines but its first: a long table needn't be shown whole. One at the end of the
/// text moves to the end of the last line with something on it, as there is no line to draw it below.
SourceSpan first_line(SourceSpan span, std::string_view text) {
    const auto offset = std::min(span.offset, text.size());
    if (offset == text.size()) {
        const auto last = text.find_last_not_of(" \t\r\n");
        return {.offset = last == std::string_view::npos ? 0 : last + 1, .length = 0};
    }
    const auto covered = text.substr(offset, span.length);
    return {.offset = offset, .length = std::min(covered.size(), covered.find_first_of("\r\n"))};
}

/// Whether the line at `offset` or one next to it, which are shown too, is too long.
bool has_long_line(std::string_view text, std::size_t offset) {
    const auto start_of_line = [&](std::size_t at) {
        const auto newline = at == 0 ? std::string_view::npos : text.rfind('\n', at - 1);
        return newline == std::string_view::npos ? std::size_t{0} : newline + 1;
    };
    auto start = start_of_line(offset);
    start = start == 0 ? 0 : start_of_line(start - 1);
    for (int line = 0; line < 3; ++line) {
        const auto end = std::min(text.find('\n', start), text.size());
        if (end - start > kMaxLine) {
            return true;
        }
        if (end == text.size()) {
            break;
        }
        start = end + 1;
    }
    return false;
}

} // namespace

std::string render_source(const Error& error) {
    const auto& location = error.location();
    if (!location || !location->text) {
        return {};
    }
    const auto span = first_line(location->span, *location->text);
    if (has_long_line(*location->text, span.offset)) {
        return {};
    }
    std::vector<miette::LabeledSpan> labels;
    labels.push_back(miette::LabeledSpan::new_primary_with_span(
        location->label.empty() ? std::optional<std::string>{} : std::optional{printable(location->label)},
        miette::SourceSpan(span.offset, span.length)));
    for (const auto& [other, label] : location->related) {
        const auto shown = first_line(other, *location->text);
        if (!has_long_line(*location->text, shown.offset)) {
            labels.push_back(miette::LabeledSpan(printable(label), shown.offset, shown.length));
        }
    }
    // The message is empty because cx prints it itself.
    auto report =
        miette::MietteDiagnostic("")
            .with_source_code(miette::NamedSource(printable(location->source_name), printable(*location->text)))
            .with_labels(std::move(labels));
    if (!error.help().empty()) {
        report = std::move(report).with_help(printable(std::string{error.help()}));
    }
    const auto readable = [&](const auto& edit) { return !has_long_line(*location->text, edit.first.offset); };
    if (location->fix && std::ranges::all_of(location->fix->edits, readable)) {
        miette::Fix fix{printable(location->fix->message)};
        for (const auto& [where, replacement] : location->fix->edits) {
            fix = std::move(fix).replace(miette::SourceSpan(where.offset, where.length), printable(replacement));
        }
        report = std::move(report).with_fix(location->fix->certain ? std::move(fix) : std::move(fix).maybe_incorrect());
    }
    std::string out;
    miette::MietteHandlerOpts()
        .color(term::colors_enabled(term::Stream::Err))
        .with_syntax_highlighting(miette::SyntaxHighlighter())
        // Logs and scripts get every sentence on one line, as in the rest of cx's output.
        .wrap_lines(term::is_interactive(term::Stream::Err))
        .build()
        .debug(report, out);
    // The first line is that of the empty message.
    out.erase(0, std::min(out.find('\n'), out.size() - 1) + 1);
    if (!out.empty() && !out.ends_with('\n')) {
        out += '\n';
    }
    return out;
}

void print(const Error& error) {
    const auto source = render_source(error);
    // Without the drawing there is no help line, so the message keeps its advice.
    term::error(source.empty() ? std::string_view{error.message()} : error.headline());
    std::print(stderr, "{}", source);
}

} // namespace cx::diagnostic
