#pragma once

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

namespace jsonw {

/// A one-line JSON object of already escaped string values.
inline std::string object(std::initializer_list<std::pair<std::string_view, std::string>> members) {
    std::string out = "{";
    for (const auto &[key, value] : members) {
        out += (out.size() == 1 ? "\"" : ", \"") + std::string{key} + "\": \"" + value + "\"";
    }
    return out + "}";
}

} // namespace jsonw
