// Copyright {{year}} the {{name}} authors. SPDX-License-Identifier: {{license}}
#include <{{id}}/{{id}}.hpp>

#include <format>

namespace {{id}} {

std::string greet(std::string_view name) {
    return std::format("{{greeting}}, {}!", name);
}

} // namespace {{id}}
