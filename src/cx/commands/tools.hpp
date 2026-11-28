#pragma once

// `cx fmt` and `cx lint` (roadmap 13): clang-format and clang-tidy over a package's
// own files (from PATH or downloaded, see provision.hpp). Each uses the project's
// `.clang-format` or `.clang-tidy` when there is one, and otherwise defaults that cx
// supplies. `cx doc` is in doc.hpp.

#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace cx::tools {

/// The package's own C and C++ files (sources and headers) in include/, src/, tests/,
/// examples/, benches/ and its explicit targets. Never dependencies. Sorted.
Result<std::vector<std::filesystem::path>> package_files(const Manifest& manifest, const PackageLayout& layout);

/// Translation units: the sources of the library and every target.
std::vector<std::filesystem::path> translation_units(const PackageLayout& layout);

struct FormatResult {
    std::vector<std::filesystem::path> unformatted; // files whose formatting differs (check mode)
    std::size_t files = 0;
};

/// The style used when the project has no .clang-format: LLVM's, with 4-space indents
/// and 120 columns (as `cx new` writes its files).
inline constexpr std::string_view kDefaultStyle =
    "{BasedOnStyle: LLVM, IndentWidth: 4, ColumnLimit: 120, AllowShortFunctionsOnASingleLine: Empty}";

/// Formats files in place, or with `check` only reports those that would change.
/// `project_style`: use the project's .clang-format instead of kDefaultStyle.
Result<FormatResult> format(const std::vector<std::filesystem::path>& files, bool check, bool project_style);

/// The clang-tidy checks used when the project has no .clang-tidy.
inline constexpr std::string_view kDefaultChecks =
    "-*,bugprone-*,-bugprone-easily-swappable-parameters,-bugprone-exception-escape,performance-*,"
    "modernize-use-nullptr,"
    "modernize-use-override,modernize-use-emplace,modernize-loop-convert,modernize-redundant-void-arg";

struct LintResult {
    std::size_t warnings = 0;
    std::size_t errors = 0;
};

/// Runs clang-tidy on each file (in parallel, `jobs` at a time) with the compile
/// commands in `build_dir`, printing its findings to stdout in file order.
Result<LintResult> lint(const std::vector<std::filesystem::path>& files, const std::filesystem::path& package_root,
                        const std::filesystem::path& build_dir, bool fix, unsigned jobs);

/// Opens a file in the desktop's default program (xdg-open, open, explorer).
Result<void> open_in_browser(const std::filesystem::path& file);

/// Whether a config file (e.g. ".clang-tidy") exists in `dir` or any parent.
bool has_config(const std::filesystem::path& dir, std::string_view name);

/// A path as a regular expression that matches it literally (for --header-filter).
std::string regex_escape(std::string_view text);

} // namespace cx::tools
