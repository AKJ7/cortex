#pragma once

// `cx doc`, Cargo-style: the API reference of a
// package and of every cx package it depends on, with Doxygen.
//
// - Each package goes to `target/doc/<name>/`, in dependency order. It writes a tag
//   file (`<name>.tag`), and reads the tag files of its dependencies, so names that
//   belong to a dependency link to its pages (`../<dep>/...`), like rustdoc's links
//   between crates. `target/doc/index.html` lists every documented package.
// - Like `cargo doc`, only the public API is documented by default: a library's
//   `include/` (and README.md as its main page). `--document-private-items` adds
//   `src/` and private members. A package without `include/` (a binary) is
//   documented from `src/`.
// - A package whose inputs, settings and dependencies' docs didn't change is not
//   generated again (a stamp in its directory), so documenting the dependencies again
//   is nearly free.
// - A package's own `Doxyfile` is included first; cx only sets the output, the tag
//   files and the defines below.
// - The enabled features are predefined (`CX_FEATURE_<PKG>_<FEATURE>=1`), as is the
//   export macro (`<ID>_EXPORT`, empty), so `#ifdef`s and declarations read as built.

#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::doc {

/// A package to document.
struct Unit {
    const Manifest* manifest = nullptr;
    std::vector<std::string> features;     // enabled features
    std::vector<std::string> dependencies; // documented cx packages it depends on, directly or not (sorted)
    bool root = false;                     // asked for (root package, member): gets warnings
    /** Has module units or imports `std`: Clang's parser is turned off for it (doxyfile_uses_clang()). */
    bool modules = false;
};

struct Options {
    bool no_deps = false;       // `--no-deps`: only the roots
    bool private_items = false; // `--document-private-items`
};

/// The packages `cx doc` documents, in dependency order: the cx packages that `roots`
/// (the root package or members) need through normal dependencies, then the roots.
/// `root_manifest` is the root package when it isn't part of `resolution.packages`.
std::vector<Unit> plan(const Resolution& resolution, const std::vector<std::string>& roots,
                       const Manifest* root_manifest, const Options& options);

/// The `INPUT` of a package's own Doxyfile (with `+=` and `\` continuations), as written
/// (relative paths are relative to the package). Empty when it sets none. What the
/// freshness stamp hashes, instead of `include/`/`src/`.
std::vector<std::filesystem::path> doxyfile_inputs(std::string_view text);

/**
 * @brief Whether a Doxyfile turns on Clang's parser (`CLANG_ASSISTED_PARSING = YES`).
 *
 * @param text The Doxyfile
 * @return Whether the last such setting says yes
 */
bool doxyfile_uses_clang(std::string_view text);

/// The Doxygen configuration of one package. `doc_dir` is `target/doc`; `css` the
/// theme stylesheet, if there is one.
std::string doxyfile(const Unit& unit, const std::filesystem::path& doc_dir, const Options& options,
                     const std::optional<std::filesystem::path>& css);

/// A documented package, as `target/doc/<name>/.cx-doc.toml` records it.
struct Entry {
    std::string name;
    std::string version;
    std::optional<std::string> description;
    bool root = false; // documented as a package of the project, not as a dependency

    bool operator==(const Entry&) const = default;
};

std::string entry_toml(const Entry& entry);
Result<Entry> parse_entry(std::string_view text);

/// `target/doc/index.html`: links to every documented package, the project's first. As
/// rustdoc's crate list, it keeps the packages of earlier runs (`cx doc -p a`, then `-p b`).
std::string index_html(std::vector<Entry> entries);

struct Generated {
    std::filesystem::path index; // the first root's index.html, or target/doc/index.html for several
    std::size_t documented = 0;  // packages generated now (the others were fresh)
};

/// Documents `units` (from plan()) into `target_dir/doc`.
Result<Generated> generate(const std::vector<Unit>& units, const std::filesystem::path& target_dir,
                           const Options& options);

} // namespace cx::doc
