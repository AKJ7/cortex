/**
 * @file skills.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx skills`: the agent skills compiled into cx, listed and written out.
 *
 * The skills in the repository's `skills/` directory are compiled into the binary at build time
 * (`cmake/EmbedSkills.cmake`), so `cx skills install` always writes the skills that describe the
 * installed cx, never an older or newer copy.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cx::skills {

/** @brief One file of a skill, as compiled into cx. */
struct EmbeddedFile {
    /** The path below the skills directory: `cx-project/SKILL.md`. */
    std::string_view path;
    std::span<const unsigned char> bytes;
};

/**
 * @brief The skill files compiled into this cx, sorted by path.
 *
 * Defined in the generated `cx_skills_data.cpp`.
 *
 * @return The files
 */
std::span<const EmbeddedFile> embedded();

/** @brief A skill: its directory name and the `description` of its SKILL.md. */
struct Skill {
    std::string name;
    std::string description;
    std::size_t files = 0;
};

/**
 * @brief The skills among `files`: one per directory with a `SKILL.md`.
 *
 * @param files Skill files, as embedded() returns them
 * @return The skills, sorted by name
 */
std::vector<Skill> list(std::span<const EmbeddedFile> files);

/**
 * @brief The `description:` of a SKILL.md's front matter.
 *
 * @param text The SKILL.md text
 * @return The description, or an empty string when there is none
 */
std::string description(std::string_view text);

/**
 * @brief Writes skill files into a directory (`<dir>/<skill>/...`).
 *
 * Files that are already up to date are left alone, and nothing else in `dir` is touched.
 *
 * @param files The files to write
 * @param dir The skills directory, e.g. `.claude/skills`
 * @param names Only these skills; empty for all of them
 * @return The number of files written or already current, or an error for an unknown name or a
 *         file that could not be written
 */
Result<std::size_t> install(std::span<const EmbeddedFile> files, const std::filesystem::path& dir,
                            const std::vector<std::string>& names = {});

} // namespace cx::skills
