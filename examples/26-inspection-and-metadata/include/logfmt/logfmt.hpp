#pragma once

#include <string>
#include <string_view>

namespace logfmt {

/// Escapes control characters and quotes in a message.
std::string escape(std::string_view message);

/// Formats one log line: as JSON with the feature `jsonw`, else as `[level] message`.
std::string line(std::string_view level, std::string_view message);

} // namespace logfmt
