#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace textutil {

/// Splits `text` into words of ASCII letters (lowercased with the feature `lowercase`).
std::vector<std::string> words(std::string_view text);

} // namespace textutil
