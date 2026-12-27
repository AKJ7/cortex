/**
 * @file spdx.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Parsing and evaluating SPDX license expressions.
 */
#include "cx/formats/spdx.hpp"

#include "cx/formats/limits.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <optional>
#include <utility>

namespace cx::spdx {
namespace {

struct Token {
    enum class Kind { Word, Open, Close, Plus, End };
    Kind kind;
    std::string text;
    std::size_t position;
};

bool id_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '.' || c == ':'; }

Result<std::vector<Token>> tokenize(std::string_view text) {
    std::vector<Token> out;
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            ++i;
        } else if (c == '(') {
            out.push_back({Token::Kind::Open, "(", i++});
        } else if (c == ')') {
            out.push_back({Token::Kind::Close, ")", i++});
        } else if (c == '+') {
            out.push_back({Token::Kind::Plus, "+", i++});
        } else if (id_char(c)) {
            const auto start = i;
            while (i < text.size() && id_char(text[i])) {
                ++i;
            }
            out.push_back({Token::Kind::Word, std::string{text.substr(start, i - start)}, start});
        } else {
            return fail("unexpected `{}` at position {}", c, i + 1);
        }
    }
    out.push_back({Token::Kind::End, "", text.size()});
    return out;
}

/// "AND", "and" -> "AND"; mixed case isn't an operator (SPDX allows only the two forms).
std::optional<std::string> operator_word(const Token& token) {
    if (token.kind != Token::Kind::Word) {
        return std::nullopt;
    }
    for (std::string_view op : {"AND", "OR", "WITH"}) {
        std::string lower{op};
        std::ranges::transform(lower, lower.begin(),
                               [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (token.text == op || token.text == lower) {
            return std::string{op};
        }
    }
    return std::nullopt;
}

class Parser {
public:
    explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

    Result<std::unique_ptr<Expression>> parse() {
        auto expr = parse_or();
        if (!expr) {
            return expr;
        }
        if (peek().kind != Token::Kind::End) {
            return unexpected();
        }
        return expr;
    }

private:
    std::vector<Token> tokens_;
    std::size_t pos_ = 0;
    std::size_t depth_ = 0; // of parentheses, each of which recurses

    [[nodiscard]] const Token& peek() const { return tokens_[pos_]; }

    [[nodiscard]] std::unexpected<Error> unexpected() const {
        const auto& t = peek();
        if (t.kind == Token::Kind::End) {
            return fail("the expression ends too early");
        }
        return fail("unexpected `{}` at position {}", t.text, t.position + 1);
    }

    Result<std::unique_ptr<Expression>> parse_binary(Expression::Kind kind, std::string_view op) {
        auto first = kind == Expression::Kind::Or ? parse_binary(Expression::Kind::And, "AND") : parse_with();
        if (!first) {
            return first;
        }
        if (operator_word(peek()) != op) {
            return first;
        }
        auto node = std::make_unique<Expression>();
        node->kind = kind;
        node->operands.push_back(std::move(*first));
        while (operator_word(peek()) == op) {
            ++pos_;
            auto next = kind == Expression::Kind::Or ? parse_binary(Expression::Kind::And, "AND") : parse_with();
            if (!next) {
                return next;
            }
            node->operands.push_back(std::move(*next));
        }
        return node;
    }

    Result<std::unique_ptr<Expression>> parse_or() { return parse_binary(Expression::Kind::Or, "OR"); }

    Result<std::unique_ptr<Expression>> parse_with() {
        auto primary = parse_primary();
        if (!primary) {
            return primary;
        }
        if (operator_word(peek()) == "WITH") {
            if ((*primary)->kind != Expression::Kind::License) {
                return fail("`WITH` must follow a license, not a parenthesized expression");
            }
            if ((*primary)->license.contains(' ')) { // `(MIT WITH a) WITH b`
                return fail("`{}` already has an exception", (*primary)->license);
            }
            ++pos_;
            if (peek().kind != Token::Kind::Word || operator_word(peek())) {
                return unexpected();
            }
            (*primary)->license += " WITH " + peek().text;
            ++pos_;
        }
        return primary;
    }

    Result<std::unique_ptr<Expression>> parse_primary() {
        if (peek().kind == Token::Kind::Open) {
            ++pos_;
            if (depth_ >= archive::kMaxNesting) {
                return fail("the parentheses are nested more than {} levels deep", archive::kMaxNesting);
            }
            ++depth_;
            auto inner = parse_or();
            --depth_;
            if (!inner) {
                return inner;
            }
            if (peek().kind != Token::Kind::Close) {
                return unexpected();
            }
            ++pos_;
            return inner;
        }
        if (peek().kind != Token::Kind::Word || operator_word(peek())) {
            return unexpected();
        }
        auto node = std::make_unique<Expression>();
        node->license = peek().text;
        ++pos_;
        if (peek().kind == Token::Kind::Plus) {
            node->license += "+";
            ++pos_;
        }
        return node;
    }
};

std::string lower(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool listed(const std::string& license, const std::vector<std::string>& allowed_list) {
    const auto key = lower(license);
    return std::ranges::any_of(allowed_list, [&](const std::string& a) { return lower(a) == key; });
}

void collect_disallowed(const Expression& e, const std::vector<std::string>& allowed_list,
                        std::vector<std::string>& out) {
    if (e.kind == Expression::Kind::License) {
        if (!listed(e.license, allowed_list) && !std::ranges::contains(out, e.license)) {
            out.push_back(e.license);
        }
        return;
    }
    for (const auto& operand : e.operands) {
        collect_disallowed(*operand, allowed_list, out);
    }
}

} // namespace

Result<std::unique_ptr<Expression>> parse(std::string_view text) {
    return tokenize(text)
        .and_then([](std::vector<Token> tokens) { return Parser{std::move(tokens)}.parse(); })
        .transform_error(context(std::format("invalid SPDX license expression `{}`", text)));
}

bool allowed(const Expression& expression, const std::vector<std::string>& allowed_list) {
    switch (expression.kind) {
    case Expression::Kind::License: return listed(expression.license, allowed_list);
    case Expression::Kind::And:
        return std::ranges::all_of(expression.operands, [&](const auto& e) { return allowed(*e, allowed_list); });
    case Expression::Kind::Or:
        return std::ranges::any_of(expression.operands, [&](const auto& e) { return allowed(*e, allowed_list); });
    }
    return false;
}

std::vector<std::string> disallowed(const Expression& expression, const std::vector<std::string>& allowed_list) {
    std::vector<std::string> out;
    collect_disallowed(expression, allowed_list, out);
    return out;
}

std::string to_string(const Expression& expression) {
    if (expression.kind == Expression::Kind::License) {
        return expression.license;
    }
    const auto op = expression.kind == Expression::Kind::And ? " AND " : " OR ";
    std::string out;
    for (std::size_t i = 0; i < expression.operands.size(); ++i) {
        const auto& operand = *expression.operands[i];
        // AND binds tighter, so only an OR inside an AND needs parentheses.
        const bool parens = expression.kind == Expression::Kind::And && operand.kind == Expression::Kind::Or;
        out += (i == 0 ? "" : op) + (parens ? "(" + to_string(operand) + ")" : to_string(operand));
    }
    return out;
}

} // namespace cx::spdx
