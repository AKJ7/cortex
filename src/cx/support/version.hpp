#pragma once

#include <string_view>

// The version comes from `package.version` in the repository's cx.toml, which is
// the single source of truth. The CMake build reads it from there; the cx build
// passes it through `[build] defines` (and CMake checks that both agree).
#ifndef CX_VERSION
#error "CX_VERSION must be defined by the build system (see cx.toml)"
#endif

namespace cx {

inline constexpr std::string_view kVersion = CX_VERSION;

} // namespace cx
