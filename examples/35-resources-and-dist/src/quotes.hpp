#pragma once

#include <filesystem>
#include <optional>
#include <string>

/// The first line of `file`, or nothing when it can't be read.
std::optional<std::string> first_line(const std::filesystem::path &file);
