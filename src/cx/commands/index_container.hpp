/**
 * @file index_container.hpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The container of `cx index check --isolated`: compilers and build tools, no other libraries, no network.
 *
 * It shows what a package takes from the machine or downloads while it is built. It isn't a boundary against
 * hostile packages.
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::index_tools {

/** @brief A container tool and an image that is ready to use. */
struct Container {
    /** `podman` or `docker`. */
    std::string program;
    /** What to run: a name, or the one cx gave the image it built. */
    std::string image;
    /** For messages: `podman, ubuntu:26.04`. */
    std::string label;
    /** What exactly the image is, as the tool identifies it. */
    std::string id;
};

/** @brief One run of cx in a container. */
struct ContainerRun {
    /** The cx program of this machine. */
    std::filesystem::path cx;
    std::vector<std::string> arguments;
    std::filesystem::path cwd;
    /** Directories that are there under the same path, which cx may write to, or only read. */
    std::vector<std::filesystem::path> writable;
    std::vector<std::filesystem::path> readable;
    std::vector<std::pair<std::string, std::string>> env;
    /** The user and group to run as. */
    std::optional<std::pair<unsigned, unsigned>> user;
};

/**
 * @brief The recipe of the image cx builds: compilers, build tools, and the C and C++ standard libraries.
 *
 * @return The text of a Containerfile
 */
std::string_view container_recipe();

/**
 * @brief The command that runs cx in a container: without a network, a home directory or credentials.
 *
 * @param container The tool and image
 * @param run What to run
 * @return The command and its arguments
 */
std::vector<std::string> container_command(const Container& container, const ContainerRun& run);

/**
 * @brief Finds Podman or Docker, and builds cx's image unless it is there already.
 *
 * @param image Another image to use; nullopt is cx's own
 * @return The container, or an error when this isn't Linux, no tool works, or this cx doesn't start in the image
 */
Result<Container> open_container(const std::optional<std::string>& image);

/** @brief Something in a build that needs the network. */
struct NetworkUse {
    /** `CMakeLists.txt:88`, relative to the package; empty when the output doesn't tell. */
    std::string place;
    /** The command there: `FetchContent_MakeAvailable(bar)`. */
    std::string command;
};

/**
 * @brief Finds out from a failed build's output whether it tried to download something.
 *
 * @param output What CMake and cx printed
 * @param sources The package's sources, to show the line
 * @return Where, or nullopt when the output doesn't look like a failed download
 */
std::optional<NetworkUse> find_network_use(std::string_view output, const std::filesystem::path& sources);

} // namespace cx::index_tools
