/**
 * @file suggest.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Finding what the user probably meant: "did you mean".
 */
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace cx {

/**
 * @brief The closest known name to a mistyped one.
 *
 * @param name What the user typed
 * @param candidates The known names, such as commands or a key's values
 * @return The closest candidate within a small edit distance, or nullopt
 */
std::optional<std::string> suggest(std::string_view name, std::span<const std::string> candidates);

} // namespace cx
