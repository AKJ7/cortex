/**
 * @file coverage.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Code coverage for `cx test --coverage` and `cx run --coverage` (roadmap 35).
 *
 * The `coverage` profile instruments the root's (members') targets: Clang's source-based
 * coverage (`-fprofile-instr-generate -fcoverage-mapping`) or GCC's `--coverage`. The
 * generated CMake writes `cx-coverage.txt` into the build tree to say which back end it
 * chose. After the programs ran, cx merges what they wrote with `llvm-profdata` and reads
 * it back through `llvm-cov export -format=lcov`, or reads `gcov --json-format`, into one
 * model (`Report`), and writes the summary, lcov, Cobertura XML and HTML itself.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace cx::coverage {

/** @brief Which compiler's instrumentation a build uses. */
enum class Backend { Llvm, Gcc };

/** @brief One function's execution count. */
struct Function {
    unsigned line = 0;
    std::uint64_t count = 0;
};

/** @brief The coverage of one source file. */
struct File {
    /** Line number -> how often it ran. Lines that aren't code are absent. */
    std::map<unsigned, std::uint64_t> lines;
    /** Function name -> where it starts and how often it ran. */
    std::map<std::string, Function> functions;
    /** (line, block, branch) -> how often it was taken; nullopt: its condition never ran. */
    std::map<std::tuple<unsigned, unsigned, unsigned>, std::optional<std::uint64_t>> branches;
};

/** @brief The coverage of every file, by absolute path. */
struct Report {
    std::map<std::string, File> files;

    /**
     * @brief Adds another report's counts to this one (the same file in several programs).
     *
     * @param other The report to add
     */
    void merge(const Report& other);
};

/** @brief Covered and total counts of one kind. */
struct Counts {
    std::size_t covered = 0;
    std::size_t total = 0;

    /** @brief "84.2%", or "-" when there is nothing to count. */
    [[nodiscard]] std::string percent() const;
};

/** @brief Lines, functions and branches. */
struct Totals {
    Counts lines;
    Counts functions;
    Counts branches;
};

/**
 * @brief The totals of one file.
 *
 * @param file The file
 * @return Its counts
 */
Totals totals(const File& file);

/**
 * @brief The totals of a whole report.
 *
 * @param report The report
 * @return The sums over its files
 */
Totals totals(const Report& report);

/**
 * @brief Reads an lcov tracefile (what `llvm-cov export -format=lcov` prints).
 *
 * @param text The tracefile
 * @return The report, or an error for a malformed record
 */
Result<Report> parse_lcov(std::string_view text);

/**
 * @brief Reads `gcov --json-format --stdout` output: one JSON document per line.
 *
 * Relative file names are relative to each document's `current_working_directory`.
 *
 * @param text The output
 * @return The report (the same file in several documents is merged), or an error for invalid JSON
 */
Result<Report> parse_gcov_json(std::string_view text);

/**
 * @brief Keeps the files `keep` accepts.
 *
 * @param report The report
 * @param keep Whether to keep a file, given its absolute path
 * @return The filtered report
 */
Report filter(const Report& report, const std::function<bool(const std::filesystem::path&)>& keep);

/**
 * @brief Writes an lcov tracefile, with absolute paths, sorted.
 *
 * @param report The report
 * @return The tracefile
 */
std::string to_lcov(const Report& report);

/**
 * @brief Writes Cobertura XML (for GitLab and Azure DevOps).
 *
 * Files are grouped into packages by their directory relative to `root`.
 *
 * @param report The report
 * @param root The project root, Cobertura's `<source>`
 * @param tool_version The cx version, for the `version` attribute
 * @return The XML document
 */
std::string to_cobertura(const Report& report, const std::filesystem::path& root, std::string_view tool_version);

/**
 * @brief The text summary: the totals, then one line per file with its line coverage.
 *
 * @param report The report
 * @param root Paths are shown relative to it
 * @return The first line ("lines 84.2% (1203/1429)  functions ...") and one per file
 */
std::vector<std::string> summary(const Report& report, const std::filesystem::path& root);

/**
 * @brief Writes a static HTML report: `index.html` and one page per source file.
 *
 * @param report The report
 * @param root Paths are shown relative to it
 * @param out_dir The directory to write (its old pages are removed)
 * @return Nothing, or an error if a file can't be written
 */
Result<void> write_html(const Report& report, const std::filesystem::path& root, const std::filesystem::path& out_dir);

/** @brief What the generated CMake wrote into `cx-coverage.txt`. */
struct BuildInfo {
    Backend backend = Backend::Llvm;
    std::filesystem::path compiler;
    std::string version;
};

/**
 * @brief Parses `cx-coverage.txt` (`backend=llvm`, `compiler=...`, `version=...`).
 *
 * @param text The file's text
 * @return The information, or an error for an unknown back end
 */
Result<BuildInfo> parse_build_info(std::string_view text);

/**
 * @brief Reads `<build_dir>/cx-coverage.txt`.
 *
 * @param build_dir The CMake build tree of a coverage build
 * @return The information, or an error if the build wasn't a coverage build
 */
Result<BuildInfo> read_build_info(const std::filesystem::path& build_dir);

/**
 * @brief Removes the results of earlier runs: `.profraw` files, or `.gcda` files in the build tree.
 *
 * @param info The build's back end
 * @param build_dir The CMake build tree
 * @param profiles_dir Where Clang's programs write their `.profraw` files
 * @return Nothing, or an error if a file can't be removed
 */
Result<void> clear(const BuildInfo& info, const std::filesystem::path& build_dir,
                   const std::filesystem::path& profiles_dir);

/**
 * @brief The `LLVM_PROFILE_FILE` pattern: one file per process and binary.
 *
 * @param profiles_dir Where the files go
 * @return The pattern
 */
std::string profile_pattern(const std::filesystem::path& profiles_dir);

/**
 * @brief Points `provision` at the coverage tools that match the compiler.
 *
 * A mismatched `llvm-cov` misreads the data, so `llvm-cov-<major>` or `llvm-cov` next to
 * the compiler (a managed Clang's own) wins over PATH; likewise `gcov-<major>`.
 *
 * @param info The build's compiler
 */
void prefer_matching_tools(const BuildInfo& info);

/**
 * @brief Runs the tools over what the programs wrote and reads the result.
 *
 * @param info The build's back end
 * @param build_dir The CMake build tree (where GCC's `.gcda` files are)
 * @param profiles_dir Where Clang's `.profraw` files are
 * @param objects The instrumented programs and shared libraries (Clang needs them)
 * @return The report, or an error if a tool is missing or fails
 */
Result<Report> collect(const BuildInfo& info, const std::filesystem::path& build_dir,
                       const std::filesystem::path& profiles_dir, const std::vector<std::filesystem::path>& objects);

} // namespace cx::coverage
