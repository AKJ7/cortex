#pragma once

// `cx install` and `cx uninstall`: installs a package's binaries (and,
// with `--lib`, its library, headers and CMake package config) into a prefix, and
// records every installed file in `<root>/.cx-installed.toml`.

#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cx::install {

inline constexpr std::string_view kRecordFile = ".cx-installed.toml";

struct Record {
    std::string name;
    std::string version;
    std::string source;
    std::vector<std::string> files; // relative to the root, `/`-separated, sorted
};

/// `--root`, else $CX_INSTALL_ROOT, else ~/.local (%LOCALAPPDATA%\cx\install on Windows).
Result<std::filesystem::path> default_root();

Result<std::vector<Record>> read_records(const std::filesystem::path& root);
Result<void> write_records(const std::filesystem::path& root, std::vector<Record> records);

/**
 * @brief Runs `cmake --install` for `components` (or copies the Ninja backend's list).
 *
 * @param build_dir The build tree
 * @param root The prefix
 * @param components The install components, e.g. `bin`
 * @param config The build type, for multi-config generators
 * @param strip Strip the installed programs (`cmake --install --strip`; the Ninja backend's copies aren't)
 * @return The installed files, relative to `root`
 */
Result<std::vector<std::string>> run(const std::filesystem::path& build_dir, const std::filesystem::path& root,
                                     const std::vector<std::string>& components, std::string_view config,
                                     bool strip = false);

/// Removes files (relative to `root`) and then directories they leave empty.
Result<std::size_t> remove_files(const std::filesystem::path& root, const std::vector<std::string>& files);

} // namespace cx::install
