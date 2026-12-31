/**
 * @file outside.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The packages of Conan, vcpkg and xmake, for an index's website to list next to its own.
 *
 * cx installs them through those package managers (`cx add --conan`, `--vcpkg`, `--xmake`). The website
 * only points at them: they aren't part of the index, and nothing cx itself reads mentions them. Their
 * recipes are programs by many authors; they are read as text, and nothing in them is run.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/** @brief A package as one package manager has it. */
struct OutsideSource {
    /** `conan`, `vcpkg` or `xmake`. */
    std::string manager;
    std::string name;
    /** Its newest version, or empty. */
    std::string version;
    /** The package's page there. */
    std::string url;
    /** What adds it to a project: a `cx add` command, or a line for `[dependencies]`. */
    std::string add;
};

/** @brief A library outside of the index, from every package manager that has it. */
struct OutsidePackage {
    std::string name;
    std::string description;
    /** Its website, only ever `http(s)://`; or empty. */
    std::string homepage;
    std::vector<OutsideSource> from;
};

/** @brief What `load_outside` found. */
struct Outside {
    /** The packages the index doesn't have, sorted by name. */
    std::vector<OutsidePackage> packages;
    /** For packages of the index: where else they are. */
    std::map<std::string, std::vector<OutsideSource>> also;
    /** Recipes that couldn't be read. */
    std::size_t skipped = 0;
    /** Lines of `same.toml` that name nothing. */
    std::vector<std::string> notes;
};

/**
 * @brief Reads checkouts of the package managers' repositories.
 *
 * @param dir A directory with `conan/` (conan-center-index), `vcpkg/` and `xmake/` (xmake-repo), each
 *            optional. `same.toml` says which of their packages are one of the index's under another name:
 *            `[gtest]` with `conan = "googletest"`; `conan = false` says that none is.
 * @param known The index's packages and the addresses that tell them apart (website, repository). A
 *              package with the same name and one of these addresses is taken for the same library.
 * @return The packages, or an error when `same.toml` can't be read
 */
Result<Outside> load_outside(const std::filesystem::path& dir,
                             const std::map<std::string, std::vector<std::string>>& known);

/**
 * @brief The repository an archive's address belongs to.
 *
 * @param url `https://github.com/fmtlib/fmt/archive/12.1.0.tar.gz`
 * @return `https://github.com/fmtlib/fmt`, or nullopt for hosts other than GitHub, GitLab and Codeberg
 */
std::optional<std::string> repository_of(std::string_view url);

/** @brief Whether a link may be shown: it starts with `https://` or `http://` and has no spaces. */
bool is_web_link(std::string_view url);

} // namespace cx::registry
