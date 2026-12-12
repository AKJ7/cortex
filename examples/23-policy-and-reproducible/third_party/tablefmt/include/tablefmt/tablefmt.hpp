#pragma once

#include <string>
#include <vector>

namespace tablefmt {

/// Renders rows as left-aligned columns, two spaces apart.
std::string render(const std::vector<std::vector<std::string>> &rows);

} // namespace tablefmt
