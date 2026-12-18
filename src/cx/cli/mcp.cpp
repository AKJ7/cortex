/**
 * @file mcp.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The Model Context Protocol server of `cx mcp`: its tools, JSON-RPC handling and stdio loop.
 */
#include "cx/cli/mcp.hpp"

#include "cx/support/process.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <iostream>
#include <print>
#include <string>
#include <utility>

namespace cx::mcp {
namespace {

/** The protocol versions this server speaks, newest first. */
constexpr std::array kProtocolVersions{"2025-06-18", "2025-03-26", "2024-11-05"};

/** Output longer than this keeps only its end, where cx's errors and summaries are. */
constexpr std::size_t kMaxOutput = 60000;

// JSON-RPC error codes.
constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;

const Param kRelease{"release", "boolean", "Build with the release profile", "--release"};
const Param kProfile{"profile", "string", "The profile to build with (e.g. `asan`)", "--profile"};
const Param kTarget{"target", "string", "The target platform triple to cross-compile for", "--target"};
const Param kLocked{"locked", "boolean", "Fail (exit code 8) if cx.lock would change", "--locked"};
const Param kFeatures{"features", "array", "Features to enable", "--features"};
const Param kAllFeatures{"all_features", "boolean", "Enable every feature", "--all-features"};
const Param kNoDefault{"no_default_features", "boolean", "Don't enable the `default` feature", "--no-default-features"};
const Param kPackage{"package", "string", "In a workspace: only this member", "--package"};

std::vector<Param> build_params(std::vector<Param> extra) {
    std::vector<Param> out{kRelease, kProfile, kTarget, kLocked, kFeatures, kAllFeatures, kNoDefault, kPackage};
    out.insert(out.end(), extra.begin(), extra.end());
    return out;
}

/** The kind of an exit code of cx, for the result text: "build-failed" for 6. */
std::string_view exit_kind(int code) {
    if (code == 0) {
        return "success";
    }
    for (const auto kind : {ErrorKind::Usage, ErrorKind::Manifest, ErrorKind::Resolution, ErrorKind::Network,
                            ErrorKind::Build, ErrorKind::Test, ErrorKind::Locked, ErrorKind::Audit}) {
        if (exit_code(kind) == code) {
            return kind_name(kind);
        }
    }
    return "other";
}

json::Value response(const json::Value& id, json::Value result) {
    json::Value out = json::Object{};
    out.set("jsonrpc", "2.0");
    out.set("id", id);
    out.set("result", std::move(result));
    return out;
}

json::Value error_response(const json::Value& id, int code, std::string message) {
    json::Value error = json::Object{};
    error.set("code", code);
    error.set("message", std::move(message));
    json::Value out = json::Object{};
    out.set("jsonrpc", "2.0");
    out.set("id", id);
    out.set("error", std::move(error));
    return out;
}

/** The JSON Schema of a tool's arguments. */
json::Value input_schema(const Tool& tool) {
    json::Value properties = json::Object{};
    std::vector<std::string> required;
    for (const auto& p : tool.params) {
        json::Value schema = json::Object{};
        schema.set("type", p.type);
        if (p.type == "array") {
            json::Value items = json::Object{};
            items.set("type", "string");
            schema.set("items", std::move(items));
        }
        schema.set("description", p.description);
        properties.set(p.name, std::move(schema));
        if (p.required) {
            required.push_back(p.name);
        }
    }
    json::Value out = json::Object{};
    out.set("type", "object");
    out.set("properties", std::move(properties));
    if (!required.empty()) {
        out.set("required", json::strings(required));
    }
    out.set("additionalProperties", false);
    return out;
}

json::Value tool_list() {
    json::Array list;
    for (const auto& tool : tools()) {
        json::Value entry = json::Object{};
        entry.set("name", tool.name);
        entry.set("description", tool.description);
        entry.set("inputSchema", input_schema(tool));
        json::Value annotations = json::Object{};
        annotations.set("readOnlyHint", tool.read_only);
        entry.set("annotations", std::move(annotations));
        list.push_back(std::move(entry));
    }
    json::Value out = json::Object{};
    out.set("tools", std::move(list));
    return out;
}

json::Value initialize_result(const json::Value* params) {
    std::string version = kProtocolVersions.front();
    if (params != nullptr) {
        if (const auto* asked = params->find("protocolVersion");
            asked != nullptr && asked->as_string() != nullptr &&
            std::ranges::contains(kProtocolVersions, *asked->as_string())) {
            version = *asked->as_string();
        }
    }
    json::Value tools_capability = json::Object{};
    tools_capability.set("listChanged", false);
    json::Value capabilities = json::Object{};
    capabilities.set("tools", std::move(tools_capability));
    json::Value info = json::Object{};
    info.set("name", "cx");
    info.set("version", kVersion);
    json::Value out = json::Object{};
    out.set("protocolVersion", version);
    out.set("capabilities", std::move(capabilities));
    out.set("serverInfo", std::move(info));
    out.set("instructions",
            "cx is the package manager and build tool of this C/C++ project (cx.toml). Build, check and test with "
            "these tools instead of CMake or the compiler. Each result ends with cx's exit code and its kind "
            "(usage, invalid-manifest, resolution-failed, network, build-failed, tests-failed, lockfile-changed, "
            "audit-findings). `help` gives any command's reference.");
    return out;
}

/** A tool's result: cx's output, then its exit code and kind; an error when the code isn't 0. */
json::Value call_result(const Ran& ran) {
    std::string text = ran.output;
    if (text.size() > kMaxOutput) {
        const auto left_out = text.size() - kMaxOutput;
        text = std::format("(the first {} characters of the output are left out)\n", left_out) + text.substr(left_out);
    }
    if (!text.empty() && !text.ends_with('\n')) {
        text += '\n';
    }
    text += std::format("[cx exited with code {} ({})]", ran.exit_code, exit_kind(ran.exit_code));
    json::Value content = json::Object{};
    content.set("type", "text");
    content.set("text", std::move(text));
    json::Value out = json::Object{};
    out.set("content", json::Array{std::move(content)});
    out.set("isError", ran.exit_code != 0);
    return out;
}

json::Value call_tool(const json::Value& id, const json::Value* params, const Runner& run) {
    const auto* name = params != nullptr ? params->find("name") : nullptr;
    if (name == nullptr || name->as_string() == nullptr) {
        return error_response(id, kInvalidParams, "`tools/call` needs the tool's `name`");
    }
    const auto* arguments = params->find("arguments");
    auto argv = command_line(*name->as_string(), arguments != nullptr ? *arguments : json::Value{});
    if (!argv) {
        return error_response(id, kInvalidParams, argv.error().message());
    }
    auto ran = run(*argv);
    if (!ran) {
        // cx itself couldn't run: report it as the tool's error, which the agent can read.
        return response(id, call_result({.exit_code = 1, .output = "error: " + ran.error().message()}));
    }
    return response(id, call_result(*ran));
}

std::optional<json::Value> handle_one(const json::Value& message, const Runner& run) {
    if (message.as_object() == nullptr) {
        return error_response(json::Value{}, kInvalidRequest, "a JSON-RPC message must be an object");
    }
    const auto* id = message.find("id");
    const auto* method = message.find("method");
    if (method == nullptr || method->as_string() == nullptr) {
        // A response from the client (we send no requests), or garbage without an id.
        return id == nullptr ? std::nullopt
                             : std::optional{error_response(*id, kInvalidRequest, "the message has no `method`")};
    }
    if (id == nullptr) {
        return std::nullopt; // notifications (`notifications/initialized`, `.../cancelled`) get no answer
    }
    const auto& name = *method->as_string();
    const auto* params = message.find("params");
    if (name == "initialize") {
        return response(*id, initialize_result(params));
    }
    if (name == "ping") {
        return response(*id, json::Object{});
    }
    if (name == "tools/list") {
        return response(*id, tool_list());
    }
    if (name == "tools/call") {
        return call_tool(*id, params, run);
    }
    return error_response(*id, kMethodNotFound, std::format("`cx mcp` has no method `{}`", name));
}

} // namespace

const std::vector<Tool>& tools() {
    static const std::vector<Tool> list{
        {"build",
         "Build the package and its dependencies (`cx build`). Compiler errors are in the output.",
         {"build"},
         build_params({{"all_targets", "boolean", "Also build tests, examples and benches", "--all-targets"}})},
        {"check",
         "Check that the sources compile, without building objects or programs (`cx check`): faster than build.",
         {"check"},
         build_params({{"all_targets", "boolean", "Also check tests, examples and benches", "--all-targets"}})},
        {"test",
         "Build and run the tests (`cx test`). The output ends with a summary of passed and failed tests.",
         {"test"},
         build_params({{"filter", "string", "Only tests whose name contains this"},
                       {"exact", "boolean", "`filter` must be the whole test name", "--exact"},
                       {"test", "array", "Only these test programs", "--test"},
                       {"no_fail_fast", "boolean", "Run every test, even after one failed", "--no-fail-fast"}})},
        {"run",
         "Build and run the package's binary (`cx run`); its output and exit code are the program's.",
         {"run"},
         build_params({{"bin", "string", "The binary to run, when there are several", "--bin"},
                       {"example", "string", "Run this example instead", "--example"},
                       {"args", "array", "Arguments for the program", "", false, true}})},
        {"fmt",
         "Format the package's sources with clang-format (`cx fmt`), or only list what isn't formatted.",
         {"fmt"},
         {{"check", "boolean", "Only list unformatted files; change nothing", "--check"}, kPackage}},
        {"add",
         "Add a dependency to cx.toml and update cx.lock (`cx add`); a registry package by default.",
         {"add"},
         {{"name", "string", "The dependency, optionally with a requirement: `fmt` or `fmt@^11`", "", true},
          {"git", "string", "A git repository URL", "--git"},
          {"tag", "string", "With git: the tag", "--tag"},
          {"branch", "string", "With git: the branch", "--branch"},
          {"rev", "string", "With git: the commit", "--rev"},
          {"path", "string", "A local directory", "--path"},
          {"system", "boolean", "An installed library found with CMake's find_package()", "--system"},
          {"dev", "boolean", "Only for tests, examples and benches", "--dev"},
          {"optional", "boolean", "Only when a feature enables it", "--optional"},
          {"features", "array", "Features of the dependency to enable", "--features"},
          kPackage}},
        {"remove",
         "Remove a dependency from cx.toml and cx.lock (`cx remove`).",
         {"remove"},
         {{"name", "string", "The dependency", "", true}, {"dev", "boolean", "Remove a dev-dependency", "--dev"}}},
        {"metadata",
         "The resolved packages, their targets, sources and features, and the build directories, as JSON "
         "(`cx metadata`).",
         {"metadata"},
         {kRelease, kProfile, kTarget, kFeatures, kAllFeatures, kPackage},
         true},
        {"tree",
         "The dependency tree (`cx tree`).",
         {"tree"},
         {{"invert", "string", "Show what depends on this package instead", "--invert"},
          {"depth", "integer", "Only this many levels", "--depth"},
          kFeatures,
          kPackage},
         true},
        {"why",
         "Why a package (or `name[feature]`) is in the build: the path from the project to it (`cx why`).",
         {"why"},
         {{"name", "string", "The package, or `name[feature]`", "", true}},
         true},
        {"why_setting",
         "Which setting adds a define or flag, or chose the compilers, with the file and line of each, or what "
         "compiles a source file and its command line (`cx why --define/--flag/--toolchain/--source`). Give one "
         "of `define`, `flag`, `toolchain` or `source`.",
         {"why"},
         {{"define", "string", "A define, e.g. `NDEBUG`", "--define"},
          {"flag", "string", "A compile or link flag, e.g. `-fsanitize=address`", "--flag"},
          {"toolchain", "boolean", "Explain the C and C++ compilers", "--toolchain"},
          {"source", "string", "A source file, relative to the project", "--source"},
          kRelease,
          kProfile,
          kTarget,
          kFeatures,
          kPackage},
         true},
        {"info",
         "A registry package: versions, features, dependencies (`cx info`); with `usage`, its usage notes.",
         {"info"},
         {{"name", "string", "The package, optionally `name@version`", "", true},
          {"usage", "boolean", "Print the package's usage notes for coding agents", "--usage"}},
         true},
        {"search",
         "Search the registry for packages (`cx search`).",
         {"search"},
         {{"query", "string", "Words in the package's name or description", "", true}},
         true},
        {"help",
         "The reference of a cx command in Markdown: arguments, options and their values (`cx help`).",
         {"help"},
         {{"command", "array", "The command and subcommand, e.g. [\"cache\", \"gc\"]; empty for every command"}},
         true},
    };
    return list;
}

Result<std::vector<std::string>> command_line(std::string_view tool_name, const json::Value& arguments) {
    const auto& list = tools();
    const auto tool = std::ranges::find(list, tool_name, &Tool::name);
    if (tool == list.end()) {
        return fail_kind(ErrorKind::Usage, "unknown tool `{}`", tool_name);
    }
    if (!arguments.is_null() && arguments.as_object() == nullptr) {
        return fail_kind(ErrorKind::Usage, "the `arguments` of `{}` must be an object", tool_name);
    }
    if (const auto* object = arguments.as_object()) {
        for (const auto& [key, _] : *object) {
            if (!std::ranges::contains(tool->params, key, &Param::name)) {
                return fail_kind(ErrorKind::Usage, "`{}` has no argument `{}`", tool_name, key);
            }
        }
    }
    std::vector<std::string> out{tool->command};
    std::vector<std::string> trailing;
    for (const auto& p : tool->params) {
        const auto* value = arguments.is_null() ? nullptr : arguments.find(p.name);
        if (value == nullptr || value->is_null()) {
            if (p.required) {
                return fail_kind(ErrorKind::Usage, "`{}` needs the argument `{}`", tool_name, p.name);
            }
            continue;
        }
        std::vector<std::string> values;
        if (p.type == "boolean") {
            const auto flag = value->as_bool();
            if (!flag) {
                return fail_kind(ErrorKind::Usage, "`{}`: `{}` must be true or false", tool_name, p.name);
            }
            if (*flag) {
                out.push_back(p.option);
            }
            continue;
        }
        if (p.type == "integer") {
            const auto number = value->as_integer();
            if (!number) {
                return fail_kind(ErrorKind::Usage, "`{}`: `{}` must be an integer", tool_name, p.name);
            }
            values.push_back(std::to_string(*number));
        } else if (p.type == "array") {
            const auto* items = value->as_array();
            if (items == nullptr) {
                return fail_kind(ErrorKind::Usage, "`{}`: `{}` must be an array of strings", tool_name, p.name);
            }
            for (const auto& item : *items) {
                if (item.as_string() == nullptr) {
                    return fail_kind(ErrorKind::Usage, "`{}`: `{}` must be an array of strings", tool_name, p.name);
                }
                values.push_back(*item.as_string());
            }
        } else {
            if (value->as_string() == nullptr) {
                return fail_kind(ErrorKind::Usage, "`{}`: `{}` must be a string", tool_name, p.name);
            }
            values.push_back(*value->as_string());
        }
        if (p.trailing) {
            trailing.insert(trailing.end(), values.begin(), values.end());
            continue;
        }
        for (const auto& v : values) {
            if (!p.option.empty()) {
                out.push_back(p.option);
            } else if (v.starts_with('-')) {
                // A positional value that looks like an option would change the command.
                return fail_kind(ErrorKind::Usage, "`{}`: `{}` can't start with `-`", tool_name, p.name);
            }
            out.push_back(v);
        }
    }
    if (tool->name == "help") {
        out.insert(out.end(), {"--format", "markdown"});
    }
    if (!trailing.empty()) {
        out.emplace_back("--");
        out.insert(out.end(), trailing.begin(), trailing.end());
    }
    return out;
}

std::optional<json::Value> handle(const json::Value& message, const Runner& run) {
    if (const auto* batch = message.as_array()) {
        if (batch->empty()) {
            return error_response(json::Value{}, kInvalidRequest, "an empty batch");
        }
        json::Array responses;
        for (const auto& item : *batch) {
            if (auto answer = handle_one(item, run)) {
                responses.push_back(std::move(*answer));
            }
        }
        return responses.empty() ? std::nullopt : std::optional<json::Value>{std::move(responses)};
    }
    return handle_one(message, run);
}

std::optional<std::string> handle_line(std::string_view line, const Runner& run) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
        line.remove_suffix(1);
    }
    if (line.empty()) {
        return std::nullopt;
    }
    auto message = json::parse(line);
    if (!message) {
        return error_response(json::Value{}, kParseError, message.error().message()).dump();
    }
    return handle(*message, run).transform([](const json::Value& answer) { return answer.dump(); });
}

Result<int> serve() {
    auto self = process::current_executable();
    if (!self) {
        return forward_error(self);
    }
    const Runner run = [&](const std::vector<std::string>& args) -> Result<Ran> {
        std::vector<std::string> argv{self->string(), "--color", "never"};
        argv.insert(argv.end(), args.begin(), args.end());
        std::string output;
        // stdin closed: the child must never read the protocol's messages.
        return process::run(argv, {.on_output = [&](std::string_view chunk) { output += chunk; },
                                   .input = std::string{},
                                   .env = {{"NO_COLOR", "1"}}})
            .transform([&](const process::Output& out) { return Ran{.exit_code = out.exit_code, .output = output}; });
    };
    std::string line;
    while (std::getline(std::cin, line)) {
        if (const auto answer = handle_line(line, run)) {
            std::println(stdout, "{}", *answer);
            std::fflush(stdout);
        }
    }
    return 0;
}

} // namespace cx::mcp
