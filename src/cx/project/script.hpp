/**
 * @file script.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Single-file programs (roadmap 40): a manifest embedded in a C or C++ source file.
 *
 * The manifest is ordinary `cx.toml` text between a `// /// cx` line and a `// ///`
 * line, each line of it prefixed with `// ` (or just `//` when empty):
 *
 *     // /// cx
 *     // [dependencies]
 *     // fmt = "^11"
 *     // ///
 *
 * The script is built as a package of its own in `<cache>/scripts/<hash>/`, whose
 * `src/main.cpp` is a copy of the script with a `#line` directive (and without a
 * shebang line), so diagnostics point at the script. The package's root is that
 * directory; paths in the manifest are relative to the script's directory.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace cx::script {

/** @brief The embedded manifest of a script. */
struct Block {
    /** The line numbers (from 0) of the `// /// cx` and the closing `// ///` lines. */
    std::size_t begin = 0;
    std::size_t end = 0;
    /** The TOML text, without the `// ` prefixes. */
    std::string toml;
};

/**
 * @brief Finds the embedded manifest in a source file.
 *
 * @param source The script's text
 * @return The block, nullopt when there is none, or an error for an unterminated block,
 *         a second block or a line without the `// ` prefix
 */
Result<std::optional<Block>> find_block(std::string_view source);

/**
 * @brief The script with its embedded manifest replaced by `toml` (or added, after a shebang line).
 *
 * @param source The script's text
 * @param block Its current block, if it has one
 * @param toml The new manifest text
 * @return The new script text
 */
std::string replace_block(std::string_view source, const std::optional<Block>& block, std::string_view toml);

/**
 * @brief Whether a `cx run` argument names a script: a C or C++ source file that exists.
 *
 * @param argument The argument
 * @return True for an existing `.c`, `.cc`, `.cpp`, `.cxx` or `.c++` file
 */
bool is_script(std::string_view argument);

/**
 * @brief Where a script is built: `<cache>/scripts/<hash of its absolute path>`.
 *
 * @param file The script (absolute)
 * @return The directory, or an error if there is no cache directory
 */
Result<std::filesystem::path> build_dir(const std::filesystem::path& file);

/**
 * @brief The package name of a script: its file stem, made a valid package name.
 *
 * @param file The script
 * @return "hello" for `hello.cpp`, "my-tool" for `my tool.cpp`, "s-2fast" for `2fast.cpp`
 */
std::string package_name(const std::filesystem::path& file);

/**
 * @brief Parses a script's manifest into the package that builds it.
 *
 * Only `[package]`, `[dependencies]`, `[features]`, `[build]` and `[profile.*]` are
 * allowed. `package.name` defaults to the file's stem and the language to the file's
 * (`.c`: C).
 *
 * @param source The script's text
 * @param file The script (absolute)
 * @param root The build directory, which becomes the package's root
 * @return The manifest, or an error for a malformed block or manifest
 */
Result<Manifest> parse(std::string_view source, const std::filesystem::path& file, const std::filesystem::path& root);

/**
 * @brief The source cx compiles: `#line 1 "<file>"`, then the script with a shebang line emptied.
 *
 * @param source The script's text
 * @param file The script (absolute), named in the `#line` directive
 * @return The text for `src/main.*`
 */
std::string compiled_source(std::string_view source, const std::filesystem::path& file);

/** @brief A script, ready to build. */
struct Prepared {
    Manifest manifest;
    std::filesystem::path file;
    /** `<file>.lock`, used when it exists, written by `cx update --script`. */
    std::filesystem::path lockfile;
};

/**
 * @brief Reads a script and writes its package into its build directory.
 *
 * Writes `src/main.*` and `cx.toml` only when they change, so a second run doesn't
 * rebuild, and copies `<file>.lock` in as `cx.lock` when it exists.
 *
 * @param file The script
 * @return The package, or an error if the script can't be read or its manifest is invalid
 */
Result<Prepared> prepare(const std::filesystem::path& file);

} // namespace cx::script
