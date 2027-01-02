/**
 * @file index_files.hpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief What the `cx index` commands share: reading and editing an index's files, and temporary directories.
 */
#pragma once

#include "cx/registry/index.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::index_tools {

/** @brief A new directory in the system's temporary directory, removed with everything in it at the end. */
class TempDir {
public:
    /**
     * @brief Makes one.
     *
     * @return The directory, or an error when it can't be made
     */
    static Result<TempDir> create();

    TempDir(TempDir&& other) noexcept : dir_{std::exchange(other.dir_, {})} {}
    TempDir& operator=(TempDir&&) = delete;
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir();

    [[nodiscard]] const std::filesystem::path& dir() const { return dir_; }

private:
    explicit TempDir(std::filesystem::path dir) : dir_{std::move(dir)} {}
    std::filesystem::path dir_;
};

/**
 * @brief Every revision of every version in a package's file.
 *
 * @param index The index directory
 * @param name The package
 * @return The entries, none when the index doesn't have the package, or an error for a malformed file
 */
Result<std::vector<registry::IndexVersion>> revisions_of(const std::filesystem::path& index, const std::string& name);

/**
 * @brief The same with one entry per version: the revision cx uses.
 *
 * @param index The index directory
 * @param name The package
 * @return The entries, oldest version first
 */
Result<std::vector<registry::IndexVersion>> versions_of(const std::filesystem::path& index, const std::string& name);

/**
 * @brief Where an entry's overlay files are.
 *
 * @param index The index directory
 * @param name The package
 * @param entry Its version and revision
 * @return `<index>/overlays/<name>/<version>`
 */
std::filesystem::path overlay_dir(const std::filesystem::path& index, const std::string& name,
                                  const registry::IndexVersion& entry);

/**
 * @brief Appends an entry to a package's file and writes its overlay files.
 *
 * An entry with `link-all` keeps the comment that the file already has for it.
 *
 * @param index The index directory
 * @param name The package
 * @param entry The entry
 * @param overlay The texts of its overlay files
 * @param notes Written above it as `# TODO:` comments
 * @return Nothing, or an error when a file can't be written
 */
Result<void> add_entry(const std::filesystem::path& index, const std::string& name, const registry::IndexVersion& entry,
                       const std::map<std::string, std::string>& overlay, const std::vector<std::string>& notes);

/**
 * @brief Downloads a file, with a status line.
 *
 * @param url Where it is
 * @return Its bytes, or an error
 */
Result<std::string> download(const std::string& url);

/** How import() begins the notes that `cx index overlay` takes care of, so that it can remove them. */
inline constexpr std::string_view kNoCMakeNote = "the sources have no top-level CMakeLists.txt";
inline constexpr std::string_view kNoTargetNote = "no CMake target is known";

/**
 * @brief Changes an entry's `targets` and overlay checksums in the text of its file.
 *
 * Everything else stays as it is written, with its comments, except the `# TODO:` lines above the entry
 * that the overlay takes care of.
 *
 * @param text The package's file
 * @param entry The entry as it should be; `version` and `revision` find it
 * @param name The package, for errors
 * @return The new text, or an error when the entry isn't there or can't be edited line by line
 */
Result<std::string> edit_overlay_fields(const std::string& text, const registry::IndexVersion& entry,
                                        const std::string& name);

} // namespace cx::index_tools
