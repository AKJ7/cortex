/**
 * @file test_process.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for running programs: Windows quoting, standard input and background children.
 */
#include "test.hpp"

#include "cx/support/process.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace cx;

namespace {

/// How CommandLineToArgvW and the MSVC runtime split a command line (without the
/// special case for the program name, which cx always quotes like any argument).
std::vector<std::string> split_windows(std::string_view line) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (true) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        if (i >= line.size()) {
            return out;
        }
        std::string arg;
        bool quoted = false;
        while (i < line.size() && (quoted || (line[i] != ' ' && line[i] != '\t'))) {
            std::size_t backslashes = 0;
            while (i < line.size() && line[i] == '\\') {
                ++backslashes;
                ++i;
            }
            if (i < line.size() && line[i] == '"') {
                arg.append(backslashes / 2, '\\');
                if (backslashes % 2 == 1) {
                    arg += '"';
                } else {
                    quoted = !quoted;
                }
                ++i;
            } else {
                arg.append(backslashes, '\\');
                if (i < line.size() && (quoted || (line[i] != ' ' && line[i] != '\t'))) {
                    arg += line[i++];
                }
            }
        }
        out.push_back(std::move(arg));
    }
}

} // namespace

TEST_CASE("process: windows quoting") {
    CHECK_EQ(process::windows_quote("plain"), "plain");
    CHECK_EQ(process::windows_quote(""), "\"\"");
    CHECK_EQ(process::windows_quote("two words"), "\"two words\"");
    CHECK_EQ(process::windows_quote("say \"hi\""), "\"say \\\"hi\\\"\"");
    CHECK_EQ(process::windows_quote("C:\\dir\\file"), "C:\\dir\\file"); // backslashes alone stay literal
    CHECK_EQ(process::windows_quote("C:\\Program Files\\"), "\"C:\\Program Files\\\\\"");
    CHECK_EQ(process::windows_quote("a\\\"b"), "\"a\\\\\\\"b\"");
    CHECK_EQ(process::windows_command_line({"cmake", "-S", "C:\\my src", ""}), "cmake -S \"C:\\my src\" \"\"");
}

TEST_CASE("process: windows quoting round-trips") {
    const std::vector<std::string> cases{"",        " ",          "\\",           "\\\\",    "\"",     "a\"",
                                         "\\\"",    "a b\\",      "a b\\\\",      "\t",      "x\\ y",  "\"\"",
                                         "-DX=a;b", "C:\\a b\\c", "trailing\\\\", "mid\\\"q", "\\\\\\\""};
    CHECK(split_windows(process::windows_command_line(cases)) == cases);
    std::mt19937 rng{1234};
    const std::string alphabet = "ab \\\"\t";
    for (int round = 0; round < 500; ++round) {
        std::vector<std::string> argv;
        for (std::size_t n = rng() % 4 + 1; n-- > 0;) {
            std::string arg;
            for (std::size_t len = rng() % 8; len-- > 0;) {
                arg += alphabet[rng() % alphabet.size()];
            }
            argv.push_back(std::move(arg));
        }
        const auto line = process::windows_command_line(argv);
        if (!CHECK(split_windows(line) == argv)) {
            break;
        }
    }
}

#ifndef _WIN32
TEST_CASE("process: standard input") {
    const auto echoed = process::run({"cat"}, {.capture_stdout = true, .input = std::string{"hello\nworld\n"}});
    REQUIRE_OK(echoed);
    CHECK_EQ(echoed->stdout_text, "hello\nworld\n");
    // A child that exits without reading its input must not take cx down (SIGPIPE).
    const auto ignored = process::run({"true"}, {.input = std::string(1U << 20U, 'x')});
    REQUIRE_OK(ignored);
    CHECK(ignored->ok());
}
#endif

#ifndef _WIN32
TEST_CASE("process: a background child, stopped with what it started (roadmap 41)") {
    auto quick = process::Child::spawn({"sh", "-c", "exit 3"});
    REQUIRE_OK(quick);
    std::optional<int> code;
    for (int i = 0; i < 500 && !code; ++i) {
        code = quick->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    CHECK(code == std::optional<int>{3});
    // A shell that started a grandchild: terminating it stops both, without waiting for them.
    auto slow = process::Child::spawn({"sh", "-c", "sleep 30 & sleep 30; wait"});
    REQUIRE_OK(slow);
    CHECK(!slow->poll().has_value());
    const auto start = std::chrono::steady_clock::now();
    CHECK_EQ(slow->terminate(std::chrono::milliseconds{2000}), 128 + 15); // SIGTERM
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds{5});
    CHECK_ERR(process::Child::spawn({"cx-no-such-program-anywhere"}));
}
#endif
