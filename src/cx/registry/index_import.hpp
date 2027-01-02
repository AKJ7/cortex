/**
 * @file index_import.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading vcpkg ports and Conan recipes, to draft index entries from them (`cx index import`).
 *
 * Both already record what an index entry needs: the upstream archive and its hash, the version, the
 * license and the dependencies. They are programs (CMake, Python), which cx only reads: nothing is run,
 * only literal values and simple variables are used, and anything conditional or computed becomes a note.
 */
#pragma once

#include "cx/registry/index.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::registry {

/** @brief What a vcpkg port or a Conan recipe says about one version of a library. */
struct Recipe {
    std::string name;
    /** The entry so far: no checksum yet, and no overlay. */
    IndexVersion entry;
    /** Where the archive is; mirrors of the same file. */
    std::vector<std::string> urls;
    /** The recorded hash of the archive in lowercase hex; one of the two is set. */
    std::string sha256;
    std::string sha512;
    /** Patches to apply to the sources, in order. */
    std::vector<std::filesystem::path> patches;
    /** Files the recipe lays over the sources, and where (relative, with `/`). */
    std::vector<std::pair<std::filesystem::path, std::string>> files;
    /** The port or recipe that each dependency of the entry comes from, by the dependency's name. */
    std::map<std::string, std::string> origins = {};
    /** The port only wraps a library of the system (`opengl`), so an index has nothing to list. */
    bool system = false;
    /** What wasn't translated, and why. */
    std::vector<std::string> notes;
};

/** The note about a port without a license, which `cx index import` replaces when it finds the license's text. */
inline constexpr std::string_view kNoLicenseNote = "vcpkg.json: the port names no license; set `license`";

/**
 * @brief Reads one port of a vcpkg checkout.
 *
 * @param ports_dir vcpkg's `ports/` directory (or the checkout itself)
 * @param port The port's name
 * @return The recipe, or an error for a port without an archive cx can use
 */
Result<Recipe> from_vcpkg_port(const std::filesystem::path& ports_dir, const std::string& port);

/**
 * @brief Reads one recipe of a ConanCenter checkout.
 *
 * @param recipes_dir conan-center-index's `recipes/` directory (or the checkout itself)
 * @param recipe The recipe's name
 * @param version The version as the recipe writes it; nullopt for the newest
 * @return The recipe, or an error for one without an archive cx can use
 */
Result<Recipe> from_conan_recipe(const std::filesystem::path& recipes_dir, const std::string& recipe,
                                 const std::optional<std::string>& version = std::nullopt);

/** @brief Reads the recipe of a port or recipe name, as from_vcpkg_port() and from_conan_recipe() do. */
using RecipeReader = std::function<Result<Recipe>(const std::string&)>;

/**
 * @brief The dependencies that an index lacks for some recipes, each after those that it needs itself.
 *
 * @param names The ports or recipes, which are part of the result only when others need them
 * @param read Reads one; a recipe that can't be read is listed, but not what it needs
 * @param has Whether the index has a package (or doesn't need it), by its name in the index
 * @return The ports or recipes to import, in the order to do it
 */
std::vector<std::string> missing_dependencies(const std::vector<std::string>& names, const RecipeReader& read,
                                              const std::function<bool(const std::string&)>& has);

/**
 * @brief A Conan requirement (`1.2.11`, `[>=1.2.11 <2]`) as cx writes it.
 *
 * An exact version becomes a caret one: ConanCenter pins what it was built with, not what it needs.
 *
 * @param text The part after `name/`
 * @return The requirement (`^1.2.11`, `>=1.2.11, <2`), or nullopt when it has no equivalent
 */
std::optional<std::string> conan_requirement(std::string_view text);

/** @brief What people look a package of another package manager up by. */
struct RecipeSummary {
    std::string name;
    /** Its newest version as the recipe writes it; empty when none is recorded. */
    std::string version = {};
    std::string description = {};
    /** Its website, then where its sources come from (as far as the recipe says). */
    std::vector<std::string> urls = {};
    /** False for programs, toolchains and the package manager's own helpers. */
    bool library = true;
};

/**
 * @brief Reads the summary of a vcpkg port.
 *
 * @param port The port's directory, with its vcpkg.json
 * @return The summary, or an error when the file can't be read
 */
Result<RecipeSummary> summarize_vcpkg_port(const std::filesystem::path& port);

/**
 * @brief Reads the summary of a ConanCenter recipe.
 *
 * @param recipe The recipe's directory, with its config.yml
 * @return The summary, or an error when the files can't be read
 */
Result<RecipeSummary> summarize_conan_recipe(const std::filesystem::path& recipe);

/**
 * @brief Reads the summary of an xmake-repo package.
 *
 * @param package The package's directory, with its xmake.lua
 * @return The summary, or an error when the file can't be read
 */
Result<RecipeSummary> summarize_xmake_package(const std::filesystem::path& package);

} // namespace cx::registry
