#pragma once

#include <string>
#include <string_view>

namespace cmake_deps {

/// "fmt <version> says hello to <name>", formatted with fmt.
std::string greeting(std::string_view name);

} // namespace cmake_deps
