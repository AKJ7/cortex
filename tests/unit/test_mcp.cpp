/**
 * @file test_mcp.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of `cx mcp`: the tools' command lines and the JSON-RPC handling, with a fake runner.
 */
#include "test.hpp"

#include "cx/cli/mcp.hpp"
#include "cx/formats/json.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace cx;

namespace {

json::Value parsed(std::string_view text) { return json::parse(text).value_or(json::Value{}); }

/** A runner that records the command line and answers with `code` and `output`. */
struct FakeCx {
    std::vector<std::vector<std::string>> calls;
    int code = 0;
    std::string output = "built\n";

    mcp::Runner runner() {
        return [this](const std::vector<std::string>& argv) -> Result<mcp::Ran> {
            calls.push_back(argv);
            return mcp::Ran{.exit_code = code, .output = output};
        };
    }
};

std::string answer(std::string_view line, FakeCx& cx) { return mcp::handle_line(line, cx.runner()).value_or(""); }

} // namespace

TEST_CASE("mcp: tools become cx command lines") {
    const auto build = mcp::command_line("build", parsed(R"({"release":true,"features":["a","b"],"locked":false})"));
    REQUIRE_OK(build);
    CHECK_EQ(*build, (std::vector<std::string>{"build", "--release", "--features", "a", "--features", "b"}));
    const auto run = mcp::command_line("run", parsed(R"({"bin":"tool","args":["--x","y"]})"));
    REQUIRE_OK(run);
    CHECK_EQ(*run, (std::vector<std::string>{"run", "--bin", "tool", "--", "--x", "y"}));
    const auto add = mcp::command_line("add", parsed(R"({"name":"fmt@^11","dev":true})"));
    REQUIRE_OK(add);
    CHECK_EQ(*add, (std::vector<std::string>{"add", "fmt@^11", "--dev"}));
    const auto tree = mcp::command_line("tree", parsed(R"({"depth":2})"));
    REQUIRE_OK(tree);
    CHECK_EQ(*tree, (std::vector<std::string>{"tree", "--depth", "2"}));
    const auto help = mcp::command_line("help", parsed(R"({"command":["cache","gc"]})"));
    REQUIRE_OK(help);
    CHECK_EQ(*help, (std::vector<std::string>{"help", "cache", "gc", "--format", "markdown"}));
    const auto none = mcp::command_line("metadata", json::Value{});
    REQUIRE_OK(none);
    CHECK_EQ(*none, std::vector<std::string>{"metadata"});

    CHECK_ERR(mcp::command_line("publish", json::Value{}));
    CHECK_ERR(mcp::command_line("add", json::Value{}));                           // `name` is required
    CHECK_ERR(mcp::command_line("build", parsed(R"({"release":"yes"})")));        // wrong type
    CHECK_ERR(mcp::command_line("build", parsed(R"({"jobs":4})")));               // not an argument of the tool
    CHECK_ERR(mcp::command_line("add", parsed(R"({"name":"--registry=evil"})"))); // a positional that is an option
}

TEST_CASE("mcp: initialize, tools/list and notifications") {
    FakeCx cx;
    const auto init = parsed(answer(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{}}})",
        cx));
    const auto* result = init.find("result");
    REQUIRE(result != nullptr);
    CHECK_EQ(*result->find("protocolVersion")->as_string(), "2024-11-05");
    CHECK_EQ(*result->find("serverInfo")->find("name")->as_string(), "cx");
    CHECK(result->find("capabilities")->find("tools") != nullptr);
    // An unknown version gets the newest one this server speaks.
    const auto newer = parsed(
        answer(R"({"jsonrpc":"2.0","id":"a","method":"initialize","params":{"protocolVersion":"2099-01-01"}})", cx));
    CHECK_EQ(*newer.find("result")->find("protocolVersion")->as_string(), "2025-06-18");
    CHECK_EQ(*newer.find("id")->as_string(), "a");

    CHECK_EQ(answer(R"({"jsonrpc":"2.0","method":"notifications/initialized"})", cx), "");
    CHECK_EQ(answer("", cx), "");
    CHECK_EQ(answer(R"({"jsonrpc":"2.0","id":2,"method":"ping"})", cx), R"({"jsonrpc":"2.0","id":2,"result":{}})");

    const auto list = parsed(answer(R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})", cx));
    const auto* tools = list.find("result")->find("tools")->as_array();
    REQUIRE(tools != nullptr);
    REQUIRE(tools->size() == mcp::tools().size());
    const auto& build = tools->front();
    CHECK_EQ(*build.find("name")->as_string(), "build");
    CHECK_EQ(*build.find("inputSchema")->find("properties")->find("release")->find("type")->as_string(), "boolean");
    CHECK(cx.calls.empty());
}

TEST_CASE("mcp: tool calls run cx and report its exit code") {
    FakeCx cx;
    const auto ok = parsed(answer(
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"test","arguments":{"filter":"parser"}}})",
        cx));
    REQUIRE(cx.calls.size() == 1);
    CHECK_EQ(cx.calls[0], (std::vector<std::string>{"test", "parser"}));
    const auto* result = ok.find("result");
    REQUIRE(result != nullptr);
    CHECK_EQ(*result->find("isError")->as_bool(), false);
    CHECK_EQ(*result->find("content")->as_array()->front().find("text")->as_string(),
             "built\n[cx exited with code 0 (success)]");

    cx.code = 7;
    cx.output = "error: 1 test failed";
    const auto failed =
        parsed(answer(R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"test"}})", cx));
    CHECK_EQ(*failed.find("result")->find("isError")->as_bool(), true);
    CHECK_EQ(*failed.find("result")->find("content")->as_array()->front().find("text")->as_string(),
             "error: 1 test failed\n[cx exited with code 7 (tests-failed)]");

    const auto bad = parsed(
        answer(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"build","arguments":{"x":1}}})", cx));
    CHECK_EQ(*bad.find("error")->find("code")->as_integer(), -32602);
    CHECK_EQ(cx.calls.size(), 2U);
}

TEST_CASE("mcp: protocol errors and batches") {
    FakeCx cx;
    CHECK(answer("{not json", cx).contains(R"("code":-32700)"));
    CHECK(answer(R"({"jsonrpc":"2.0","id":1,"method":"resources/list"})", cx).contains(R"("code":-32601)"));
    CHECK(answer(R"([1])", cx).contains(R"("code":-32600)"));
    const auto batch =
        answer(R"([{"jsonrpc":"2.0","id":1,"method":"ping"},{"jsonrpc":"2.0","method":"notifications/x"}])", cx);
    CHECK_EQ(batch, R"([{"jsonrpc":"2.0","id":1,"result":{}}])");
}
