/**
 * @file source_scan.hpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief What an upstream project's sources say about it: CMake targets, headers and the license.
 *
 * `cx index import` completes its drafts with it, and `cx index check` and `cx index overlay` use the same
 * answers. Nothing is evaluated or run: CMake files are tokenized and read command by command, with only
 * simple variables expanded.
 */
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::registry {

/** @brief A library target of a CMake project. */
struct FoundTarget {
    std::string name;
    /** Where it is declared, relative to the project, with `/`. */
    std::string file;
    int line = 0;
};

/** @brief What a CMake project says. */
struct CMakeFacts {
    /** Whether there is a CMakeLists.txt. */
    bool project = false;
    /** The libraries a user could link, the likeliest first. */
    std::vector<FoundTarget> targets;
    /** Whether the first of them stands out, so that it can be used without asking. */
    bool clear = false;
    /** The version of its `cmake_minimum_required` and the line, when CMake 4 refuses it (older than 3.5). */
    std::optional<std::pair<std::string, int>> old_minimum;
};

/**
 * @brief Reads a CMake project's library targets, without running CMake.
 *
 * Tests, examples and bundled libraries are left out, and so are names cx can't work out.
 *
 * @param dir The directory of its CMakeLists.txt
 * @param package The package's name, which its main target usually has too
 * @return What was found; empty without a CMakeLists.txt
 */
CMakeFacts scan_cmake(const std::filesystem::path& dir, std::string_view package);

/**
 * @brief The header a test program can include: the one named after the package, or the only one there is.
 *
 * @param files The package's headers, relative to an include directory, with `/`
 * @param name The package's name
 * @return The header, or nullopt when none stands out
 */
std::optional<std::string> main_header(const std::vector<std::string>& files, std::string_view name);

/**
 * @brief The headers in a directory, relative to it, with `/`.
 *
 * @param dir The directory
 * @param recursive Whether to look below it too
 * @return The headers, sorted
 */
std::vector<std::string> headers_in(const std::filesystem::path& dir, bool recursive);

/** @brief The header of a package, as far as its sources tell. */
struct HeaderFacts {
    /** main_header() of `include/`, else of the top directory: what `cx index check` includes by itself. */
    std::optional<std::string> header;
    /** Without one: a few that are likely, the likeliest first. */
    std::vector<std::string> candidates;
};

/**
 * @brief Looks for the header a program would include.
 *
 * @param sources The unpacked sources
 * @param package The package's name
 * @return The header, or candidates
 */
HeaderFacts find_header(const std::filesystem::path& sources, std::string_view package);

/**
 * @brief Recognizes the text of a common license.
 *
 * The title, copyright lines, case, punctuation and line breaks don't matter; any other difference does.
 *
 * @param text The text of a LICENSE file
 * @return Its SPDX identifier, or nullopt for anything else, also when more text follows
 */
std::optional<std::string> recognize_license(std::string_view text);

/**
 * @brief Looks for a file at the top of the sources that is the text of a common license.
 *
 * @param sources The unpacked sources
 * @return The file's name and the license's SPDX identifier; nullopt when there is none, or when there are
 *         several with different licenses
 */
std::optional<std::pair<std::string, std::string>> find_license(const std::filesystem::path& sources);

} // namespace cx::registry
