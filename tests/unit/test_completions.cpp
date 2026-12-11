/**
 * @file test_completions.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of the shell completion scripts and `cx __complete`'s values (roadmap 49).
 */
#include "test.hpp"

#include "cx/cli/completions.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <vector>

using namespace cx;
using args::Complete;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void write(const TempDir& dir, const std::string& file, std::string_view text) {
    (void)fs::write_file(dir.path / file, text);
}

/** A small table like cx's: options with fixed values, dynamic ones, a subcommand and trailing arguments. */
std::vector<args::Command> table() {
    args::Option color{"color", 0, "WHEN", "Use colors", false, false, {"auto", "always", "never"}};
    args::Option bin{"bin", 0, "NAME", "Binary to run", false, true, {}, Complete::Bin};
    args::Option features{"features", 'F', "LIST", "Features to enable", true, false, {}, Complete::Feature};
    args::Command run{"run", "Run a binary", {}, {color, bin, features}, "Arguments passed to the program"};
    args::Command gc{"gc", "Remove old entries", {}, {{"max-age", 0, "AGE", "How old (it's 90d)"}}, std::nullopt};
    args::Command cache{"cache", "Show or clean up the cache", {}, {{"dry-run", 0, "", "Change nothing"}}, std::nullopt};
    cache.subcommands = {gc, {"info", "Show the cache", {}, {}, std::nullopt}};
    args::Command shells{"completions",
                         "Print a completion script",
                         {{"SHELL", "The shell", true, {"bash", "zsh"}}},
                         {},
                         std::nullopt};
    return {run, cache, shells};
}

} // namespace

TEST_CASE("completions: shells") {
    CHECK_OK(completions::parse_shell("bash"));
    CHECK_OK(completions::parse_shell("pwsh"));
    CHECK_ERR(completions::parse_shell("tcsh"));
    for (const auto& name : completions::shell_names()) {
        CHECK_OK(completions::parse_shell(name));
    }
}

TEST_CASE("completions: every command, subcommand, option and fixed value is in each script") {
    const auto commands = table();
    for (const auto shell : {completions::Shell::Bash, completions::Shell::Zsh, completions::Shell::Fish,
                             completions::Shell::PowerShell}) {
        const auto text = completions::script(shell, commands);
        for (std::string_view word : {"run", "cache", "gc", "info", "completions", "help", "color", "bin", "features",
                                      "max-age", "dry-run", "always", "never", "bash", "zsh", "__complete", "bin",
                                      "feature", "quiet", "offline"}) {
            CHECK(text.find(word) != std::string::npos);
        }
        // The same table always gives the same script.
        CHECK_EQ(text, completions::script(shell, commands));
    }
}

TEST_CASE("completions: bash script structure") {
    const auto text = completions::script(completions::Shell::Bash, table());
    CHECK(text.find("complete -F _cx cx") != std::string::npos);
    // A subcommand's key is its path, and it inherits its parent's options.
    CHECK(text.find("\"cache gc\") echo \"--dry-run --max-age --help -h\" ;;") != std::string::npos);
    CHECK(text.find("\"cache 0\") _cx_reply \"gc info\" ;;") != std::string::npos);
    CHECK(text.find("\"run --color\") _cx_reply \"auto always never\" ;;") != std::string::npos);
    CHECK(text.find("\"run --bin\") _cx_dynamic bin ;;") != std::string::npos);
    CHECK(text.find("\"run --features\"|\"run -F\") _cx_dynamic feature ;;") != std::string::npos);
    CHECK(text.find("\"completions 0\") _cx_reply \"bash zsh\" ;;") != std::string::npos);
    CHECK(text.find("\"run \"*) _cx_files ;;") != std::string::npos);
}

TEST_CASE("completions: quoting in zsh, fish and PowerShell") {
    // "How old (it's 90d)" has a quote each shell escapes its own way.
    CHECK(completions::script(completions::Shell::Zsh, table()).find("it'\\''s 90d") != std::string::npos);
    CHECK(completions::script(completions::Shell::Fish, table()).find("it\\'s 90d") != std::string::npos);
    CHECK(completions::script(completions::Shell::PowerShell, table()).find("it''s 90d") != std::string::npos);
    const auto zsh = completions::script(completions::Shell::Zsh, table());
    CHECK(zsh.find("'*'{-F+,--features=}'[Features to enable]:LIST:_cx_dynamic feature'") != std::string::npos);
    CHECK(zsh.find("_cx_command_cache__gc()") != std::string::npos);
}

TEST_CASE("completions: kinds round-trip") {
    for (const auto kind : {Complete::Bin, Complete::Example, Complete::Bench, Complete::Test, Complete::Fuzz,
                            Complete::Member, Complete::Feature, Complete::Profile, Complete::Dependency,
                            Complete::Locked, Complete::Command}) {
        const auto name = completions::kind_name(kind);
        REQUIRE(!name.empty());
        CHECK(completions::parse_kind(name) == std::optional<Complete>{kind});
    }
    CHECK(completions::kind_name(Complete::File).empty());
    CHECK(!completions::parse_kind("nope").has_value());
}

TEST_CASE("completions: values from a workspace") {
    TempDir dir;
    write(dir, "cx.toml", "[workspace]\nmembers = [\"app\", \"util\"]\n[profile.asan]\ninherits = \"debug\"\n");
    write(dir, "app/cx.toml",
          "[package]\nname = \"app\"\n[features]\nfast = []\n[dependencies]\n"
          "util = { path = \"../util\" }\njson = { path = \"../json\", optional = true }\n"
          "[dev-dependencies]\ncheck = { path = \"../check\" }\n");
    write(dir, "app/src/main.cpp", "int main() {}\n");
    write(dir, "app/src/bin/tool.cpp", "int main() {}\n");
    write(dir, "app/examples/demo.cpp", "int main() {}\n");
    write(dir, "app/tests/smoke.cpp", "int main() {}\n");
    write(dir, "util/cx.toml", "[package]\nname = \"util\"\n[features]\nextra = []\n");
    write(dir, "util/src/main.cpp", "int main() {}\n");
    write(dir, "cx.lock", "version = 2\n\n[[package]]\nname = \"app\"\nversion = \"0.1.0\"\nsource = \"path+app\"\n\n"
                          "[[package]]\nname = \"fmt\"\nversion = \"11.0.0\"\nsource = \"registry+file:///r\"\n");

    const std::vector<std::string> none;
    using V = std::vector<std::string>;
    // At the root: every member.
    CHECK_EQ(completions::candidates(Complete::Member, none, dir.path), (V{"app", "util"}));
    CHECK_EQ(completions::candidates(Complete::Bin, none, dir.path), (V{"app", "tool", "util"}));
    CHECK_EQ(completions::candidates(Complete::Feature, none, dir.path), (V{"extra", "fast", "json"}));
    // `-p` (in each spelling) and a member's directory pick one member.
    CHECK_EQ(completions::candidates(Complete::Bin, V{"run", "-p", "util"}, dir.path), (V{"util"}));
    CHECK_EQ(completions::candidates(Complete::Bin, V{"run", "--package=util"}, dir.path), (V{"util"}));
    CHECK_EQ(completions::candidates(Complete::Bin, V{"run", "--package", "=", "util"}, dir.path), (V{"util"}));
    CHECK_EQ(completions::candidates(Complete::Feature, none, dir.path / "app"), (V{"fast", "json"}));
    CHECK_EQ(completions::candidates(Complete::Example, none, dir.path / "app"), (V{"demo"}));
    CHECK_EQ(completions::candidates(Complete::Test, none, dir.path / "app"), (V{"smoke"}));
    CHECK_EQ(completions::candidates(Complete::Dependency, none, dir.path / "app"), (V{"check", "json", "util"}));
    CHECK_EQ(completions::candidates(Complete::Profile, none, dir.path),
             (V{"asan", "coverage", "debug", "fuzz", "release"}));
    // cx.lock's packages, without the workspace's own.
    CHECK_EQ(completions::candidates(Complete::Locked, none, dir.path / "app"), (V{"fmt"}));
}

TEST_CASE("completions: no project, no values") {
    TempDir dir;
    CHECK(completions::candidates(Complete::Bin, {}, dir.path).empty());
    write(dir, "cx.toml", "this is not toml [");
    CHECK(completions::candidates(Complete::Feature, {}, dir.path).empty());
    CHECK(completions::candidates(Complete::File, {}, dir.path).empty());
}
