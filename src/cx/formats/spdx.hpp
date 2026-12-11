/**
 * @file spdx.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief SPDX license expressions: a parser and an evaluator against a list of allowed licenses.
 *
 * Used by `[policy] licenses` (roadmap 53). The grammar is SPDX 2.3's annex D: license
 * identifiers (with an optional `+`), `LicenseRef-`/`DocumentRef-` references, `WITH`,
 * `AND`, `OR` and parentheses. `AND` binds tighter than `OR`, `WITH` tighter than both.
 */
#pragma once

#include "cx/support/error.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cx::spdx {

/** @brief One node of a parsed expression. */
struct Expression {
    enum class Kind { License, And, Or };
    Kind kind = Kind::License;
    /** A license: its identifier as written, with `+` and ` WITH <exception>` when present. */
    std::string license;
    /** And/Or: the operands, in order. */
    std::vector<std::unique_ptr<Expression>> operands;
};

/**
 * @brief Parses an SPDX license expression.
 *
 * Operators are accepted in upper or lower case (`AND`, `and`).
 *
 * @param text The expression, e.g. `MIT OR Apache-2.0`
 * @return The expression tree, or an error that names the position of the problem
 */
Result<std::unique_ptr<Expression>> parse(std::string_view text);

/**
 * @brief Tells whether an expression is satisfied by a list of allowed licenses.
 *
 * A license passes if it is in `allowed` (case-insensitively, `+` and `WITH` included, so
 * `GPL-2.0-only WITH Classpath-exception-2.0` needs that whole text allowed). `OR` passes if
 * either side does, `AND` if both do.
 *
 * @param expression The parsed expression
 * @param allowed The allowed license texts
 * @return Whether the expression is allowed
 */
bool allowed(const Expression& expression, const std::vector<std::string>& allowed);

/**
 * @brief The licenses of an expression that aren't allowed, for messages.
 *
 * @param expression The parsed expression
 * @param allowed The allowed license texts
 * @return The licenses as written, in order, without duplicates
 */
std::vector<std::string> disallowed(const Expression& expression, const std::vector<std::string>& allowed);

/**
 * @brief Writes an expression back as normalized text (single spaces, upper-case operators,
 *        parentheses only where needed).
 *
 * @param expression The parsed expression
 * @return The text
 */
std::string to_string(const Expression& expression);

} // namespace cx::spdx
