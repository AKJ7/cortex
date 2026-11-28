#pragma once

// `--message-format json` (roadmap 14): one JSON object per line on stdout, for
// IDEs and CI. Status lines stay on stderr either way.
//
// Every message has "reason" and "format_version" (currently 1); fields are only
// ever added within a format version.

#include "cx/formats/json.hpp"
#include "cx/resolve/resolver.hpp"

#include <string_view>

namespace cx::messages {

inline constexpr int kFormatVersion = 1;

enum class Format { Human, Json };

Result<Format> parse_format(std::string_view text);
void set_format(Format format);
[[nodiscard]] bool json_mode();

/// A new message object: {"reason":<reason>,"format_version":1}.
json::Value message(std::string_view reason);

/// Prints one message line to stdout.
void emit(const json::Value& message);

/// One package of a resolution: name, version, source, kind, features, dependencies.
json::Value package(const ResolvedPackage& pkg, const Resolution& resolution);

/// {"reason":"resolved","packages":[...]}
json::Value resolved(const Resolution& resolution);

} // namespace cx::messages
