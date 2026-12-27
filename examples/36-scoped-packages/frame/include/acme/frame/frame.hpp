#pragma once

#include <string>
#include <string_view>

namespace acme::frame {

/// `line` between brackets.
inline std::string framed(std::string_view line) {
    return "[ " + std::string{line} + " ]";
}

} // namespace acme::frame
