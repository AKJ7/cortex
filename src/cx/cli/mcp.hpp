/**
 * @file mcp.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx mcp`: cx's commands as tools of a Model Context Protocol server on stdio.
 *
 * A coding agent starts `cx mcp` in a project and calls tools such as `build`, `test` or
 * `metadata` instead of running cx in a shell. Messages are JSON-RPC 2.0, one per line on
 * stdin and stdout (MCP's stdio transport); nothing else is written to stdout. Every tool
 * call runs the installed cx as a child process (with its standard input closed, so it never
 * reads the protocol's messages) and returns its output with the exit code and its kind.
 *
 * The protocol handling (handle()) is kept apart from the process running, so tests can
 * drive it with a fake runner.
 */
#pragma once

#include "cx/formats/json.hpp"
#include "cx/support/error.hpp"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::mcp {

/** @brief One argument of a tool, and how it becomes a cx argument. */
struct Param {
    std::string name;
    /** The JSON Schema type: "boolean", "string", "integer" or "array" (of strings). */
    std::string type;
    std::string description;
    /** The cx option it sets (`--release`); empty for a positional argument. */
    std::string option = {};
    bool required = false;
    /** An array passed after `--` (the program's arguments of `run`). */
    bool trailing = false;
};

/** @brief A tool: a cx command with the arguments an agent may set. */
struct Tool {
    std::string name;
    std::string description;
    /** The cx command words: {"build"}. */
    std::vector<std::string> command;
    std::vector<Param> params;
    /** Whether the tool only reads (MCP's `readOnlyHint`). */
    bool read_only = false;
};

/** @brief The tools `cx mcp` offers, in the order `tools/list` lists them. */
const std::vector<Tool>& tools();

/**
 * @brief The cx command line for a tool call.
 *
 * @param tool The tool's name
 * @param arguments The call's `arguments` object (or null)
 * @return The arguments after `cx`, or an error for an unknown tool, a missing required
 *         argument or one of the wrong type
 */
Result<std::vector<std::string>> command_line(std::string_view tool, const json::Value& arguments);

/** @brief What running cx gave: its exit code and its output (stdout and stderr together). */
struct Ran {
    int exit_code = 0;
    std::string output;
};

/** @brief Runs cx with the given arguments (after `cx`). */
using Runner = std::function<Result<Ran>(const std::vector<std::string>&)>;

/**
 * @brief Answers one JSON-RPC message (or a batch).
 *
 * @param message The parsed message
 * @param run How tools run cx
 * @return The response, or nullopt for a notification (which gets none)
 */
std::optional<json::Value> handle(const json::Value& message, const Runner& run);

/**
 * @brief Answers one line of the stdio transport.
 *
 * @param line The line, without its newline
 * @param run How tools run cx
 * @return The response line (compact JSON), or nullopt when there is nothing to send
 */
std::optional<std::string> handle_line(std::string_view line, const Runner& run);

/**
 * @brief `cx mcp`: serves stdin and stdout until stdin ends.
 *
 * @return 0 when stdin ends, or an error when cx can't find its own executable
 */
Result<int> serve();

} // namespace cx::mcp
