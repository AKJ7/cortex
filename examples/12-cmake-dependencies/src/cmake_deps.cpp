#include <cmake_deps/cmake_deps.hpp>

#include <fmt/format.h>

namespace cmake_deps {

std::string greeting(std::string_view name) {
    return fmt::format("fmt {}.{}.{} says hello to {}", FMT_VERSION / 10000, FMT_VERSION / 100 % 100, FMT_VERSION % 100,
                       name);
}

} // namespace cmake_deps
