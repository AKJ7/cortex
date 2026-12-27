#pragma once

#include <string>
#include <vector>

namespace pathkit {

/// The character between directories on this platform.
char separator();

/// Where this platform wants temporary files.
std::string temp_directory();

/// `parts` with the separator between them.
std::string join(const std::vector<std::string> &parts);

} // namespace pathkit
