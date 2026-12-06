/**
 * @file test_external.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for aliases, external subcommands and "did you mean" suggestions (roadmap 48).
 */
#include "test.hpp"

#include "cx/cli/external.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <vector>

using namespace cx;
namespace external = cx::cli::external;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Result<config::Config> config_from(std::string_view text) {
    return toml::parse(text).and_then([](toml::Table table) {
        return config::merge({config::Layer{.origin = "test config", .table = std::move(table)}});
    });
}

const std::vector<std::string> kBuiltins{"build", "run", "test", "help", "version"};

} // namespace

TEST_CASE("external: aliases as strings and lists") {
    const auto config = config_from("[alias]\nbr = \"build  --release\\t--features full\"\n"
                                    "t = [\"test\", \"--features\", \"a b\"]\n");
    REQUIRE_OK(config);
    const auto br = external::expand_alias("br", *config, kBuiltins);
    REQUIRE_OK(br);
    REQUIRE(br->has_value());
    CHECK_EQ(**br, (std::vector<std::string>{"build", "--release", "--features", "full"}));
    // A list keeps its items whole, spaces and all.
    const auto t = external::expand_alias("t", *config, kBuiltins);
    REQUIRE_OK(t);
    REQUIRE(t->has_value());
    CHECK_EQ(**t, (std::vector<std::string>{"test", "--features", "a b"}));
    const auto none = external::expand_alias("other", *config, kBuiltins);
    REQUIRE_OK(none);
    CHECK(!none->has_value());
    CHECK_EQ(config->alias_names(), (std::vector<std::string>{"br", "t"}));
}

TEST_CASE("external: aliases can't replace built-in commands or name other aliases") {
    const auto config = config_from("[alias]\nbuild = \"run\"\nbr = \"build --release\"\nloop = \"br\"\n"
                                    "self = \"self\"\n");
    REQUIRE_OK(config);
    // Shadowed by the built-in command: ignored, not expanded.
    const auto build = external::expand_alias("build", *config, kBuiltins);
    REQUIRE_OK(build);
    CHECK(!build->has_value());
    // An alias of an alias is an error, so expansion can't loop.
    const auto loop = external::expand_alias("loop", *config, kBuiltins);
    REQUIRE(!loop);
    CHECK(loop.error().message().find("refers to the alias `br`") != std::string::npos);
    const auto self = external::expand_alias("self", *config, kBuiltins);
    CHECK_ERR(self);
}

TEST_CASE("external: alias values are checked") {
    CHECK_ERR(config_from("[alias]\nempty = \"  \"\n"));
    CHECK_ERR(config_from("[alias]\nnum = 3\n"));
    CHECK_ERR(config_from("[alias]\nmixed = [\"build\", 3]\n"));
    CHECK_ERR(config_from("[alias]\nblank = [\"build\", \"\"]\n"));
    CHECK_ERR(config::check_key("alias.bad/name"));
    CHECK_OK(config::check_key("alias.br"));
    const auto set = config::parse_setting("alias.br", "build --release");
    REQUIRE_OK(set);
    CHECK_EQ(set->as_string(), std::string{"build --release"});
}

TEST_CASE("external: did you mean") {
    const std::vector<std::string> names{"build", "bench", "check", "clean", "hello", "test", "tree"};
    CHECK_EQ(external::suggest("buidl", names), std::optional<std::string>{"build"});
    CHECK_EQ(external::suggest("tset", names), std::optional<std::string>{"test"});
    CHECK_EQ(external::suggest("helo", names), std::optional<std::string>{"hello"});
    CHECK_EQ(external::suggest("chekc", names), std::optional<std::string>{"check"});
    CHECK_EQ(external::suggest("xyzzy", names), std::optional<std::string>{});
    CHECK_EQ(external::suggest("b", names), std::optional<std::string>{});
}

#ifndef _WIN32
TEST_CASE("external: programs are found only in the given directories") {
    TempDir dir;
    const auto bin = dir.path / "bin";
    REQUIRE_OK(fs::create_directories(bin));
    REQUIRE_OK(fs::write_file(bin / "cx-hello", "#!/bin/sh\nexit 0\n"));
    REQUIRE_OK(fs::write_file(bin / "cx-data", "not a program\n"));
    REQUIRE_OK(fs::write_file(bin / "cx-", "#!/bin/sh\n"));
    std::error_code ec;
    using std::filesystem::perms;
    std::filesystem::permissions(bin / "cx-hello", perms::owner_all, ec);
    std::filesystem::permissions(bin / "cx-", perms::owner_all, ec);
    const std::vector<std::filesystem::path> dirs{bin};
    CHECK_EQ(external::find("hello", dirs), std::optional{bin / "cx-hello"});
    CHECK(!external::find("data", dirs)); // not executable
    CHECK(!external::find("../bin/cx-hello", dirs));
    CHECK(!external::find("hello", {}));
    const auto all = external::list(dirs);
    CHECK_EQ(all.size(), std::size_t{1});
    CHECK(all.contains("hello"));
}

TEST_CASE("external: PATH's relative entries are not searched") {
    const char* old = std::getenv("PATH");
    const std::string saved = old != nullptr ? old : "";
    ::setenv("PATH", "/usr/bin::relative/dir:.:/bin", 1);
    const auto dirs = process::path_directories();
    ::setenv("PATH", saved.c_str(), 1);
    CHECK_EQ(dirs, (std::vector<std::filesystem::path>{"/usr/bin", "/bin"}));
}

TEST_CASE("process: environment variables for the child") {
    const auto out = process::run({"sh", "-c", "printf '%s|%s' \"$CX_TEST_A\" \"$HOME\""},
                                  {.capture_stdout = true, .env = {{"CX_TEST_A", "one two"}, {"HOME", "/x"}}});
    REQUIRE_OK(out);
    CHECK_EQ(out->stdout_text, std::string{"one two|/x"});
}
#endif
