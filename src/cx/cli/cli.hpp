/**
 * @file cli.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The entry points of `cx` and `cx-registry`, and cx's command table.
 */
#pragma once

#include "cx/cli/args.hpp"

#include <vector>

namespace cx::cli {

/** @brief Entry point of the `cx` command line. Returns the process exit code. */
int main(int argc, char** argv);

/** @brief Entry point of `cx-registry`, the registry server. Returns the process exit code. */
int registry_main(int argc, char** argv);

/**
 * @brief The built-in commands, in the order `cx --help` lists them (`help` isn't one).
 *
 * The same table drives `--help`, the completion scripts and `cx help --format json|markdown`.
 *
 * @return The commands' declarations
 */
std::vector<args::Command> command_table();

} // namespace cx::cli
