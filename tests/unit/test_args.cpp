/**
 * @file test_args.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for the argument parser: options, trailing arguments, subcommands and help.
 */
#include "test.hpp"

#include "cx/cli/args.hpp"

using namespace cx;

namespace {
const args::Command kRun{
    "run",
    "Run",
    {},
    {{"release", 'r', "", "release"}, {"jobs", 'j', "N", "jobs"}, {"target", 0, "T", "target", true}},
    "program args",
};

Result<args::Matches> parse(std::vector<std::string> argv) { return args::parse(kRun, argv); }
} // namespace

TEST_CASE("args: flags and values") {
    const auto m = parse({"-r", "--jobs=4", "--target", "a", "--target", "b"});
    REQUIRE_OK(m);
    CHECK(m->flag("release"));
    CHECK_EQ(m->value("jobs").value_or(""), "4");
    CHECK_EQ(m->values("target").size(), 2u);
}

TEST_CASE("args: short option with attached value") {
    const auto m = parse({"-j8"});
    REQUIRE_OK(m);
    CHECK_EQ(m->value("jobs").value_or(""), "8");
}

TEST_CASE("args: trailing arguments") {
    const auto m = parse({"-r", "--", "--not-a-flag", "x"});
    REQUIRE_OK(m);
    REQUIRE(m->trailing().size() == 2u);
    CHECK_EQ(m->trailing()[0], "--not-a-flag");
    const auto implicit = parse({"hello", "--world"});
    REQUIRE_OK(implicit);
    CHECK_EQ(implicit->trailing().size(), 2u);
}

TEST_CASE("args: names between options") {
    args::Command update{"update", "Update", {}, {{"precise", 0, "VERSION", "exact version"}}, "names"};
    update.trailing_names = true;
    const auto parse_update = [&](std::vector<std::string> argv) { return args::parse(update, argv); };
    const auto m = parse_update({"zlib", "--precise", "1.3.1", "fmt"});
    REQUIRE_OK(m);
    CHECK_EQ(m->trailing(), (std::vector<std::string>{"zlib", "fmt"}));
    CHECK_EQ(m->value("precise"), std::optional<std::string>{"1.3.1"});
    // Unknown options are still errors, and `--` still ends the options.
    CHECK_ERR(parse_update({"zlib", "--nope"}));
    const auto after = parse_update({"zlib", "--", "--precise"});
    REQUIRE_OK(after);
    CHECK_EQ(after->trailing(), (std::vector<std::string>{"zlib", "--precise"}));
}

TEST_CASE("args: errors") {
    CHECK_ERR(parse({"--nope"}));
    CHECK_ERR(parse({"--jobs"}));
    CHECK_ERR(parse({"--release=yes"}));
    CHECK_ERR(parse({"-j", "1", "-j", "2"}));
}

TEST_CASE("args: options whose value may be left out") {
    const args::Command run{"run", "Run", {}, {{"example", 0, "NAME", "example", true, true}}, "program args"};
    const auto parse_run = [&](std::vector<std::string> argv) { return args::parse(run, argv); };
    auto named = parse_run({"--example", "wc", "--", "x"});
    REQUIRE_OK(named);
    CHECK_EQ(named->value("example"), std::optional<std::string>{"wc"});
    CHECK_EQ(named->trailing(), std::vector<std::string>{"x"});
    // Without a value (at the end, or before another option or `--`): present and empty.
    for (const auto& argv : {std::vector<std::string>{"--example"}, std::vector<std::string>{"--example", "--"},
                             std::vector<std::string>{"--example", "--example", "a"}}) {
        auto bare = parse_run(argv);
        REQUIRE_OK(bare);
        CHECK(bare->flag("example"));
        CHECK_EQ(bare->values("example").front(), std::string{});
    }
    // Repeatable, and `--example=` works too.
    auto both = parse_run({"--example", "a", "--example=b"});
    REQUIRE_OK(both);
    CHECK_EQ(both->values("example"), (std::vector<std::string>{"a", "b"}));
    // Help shows the value as optional.
    CHECK(args::help(run).contains("--example [<NAME>]"));
}

namespace {
const args::Command kCache{
    "cache",
    "Cache",
    {},
    {{"verbose", 'v', "", "verbose"}},
    std::nullopt,
    {{"info", "Show it", {}, {}, std::nullopt},
     {"gc", "Clean up", {}, {{"max-age", 0, "AGE", "age"}, {"kind", 0, "KIND", "kind", true}}, std::nullopt},
     {"get", "Get", {{"KEY", "key", true}}, {}, "more"}},
};

Result<args::Matches> parse_cache(std::vector<std::string> argv) { return args::parse(kCache, argv); }
} // namespace

TEST_CASE("args: subcommands") {
    auto gc = parse_cache({"gc", "--max-age", "30d", "-v"});
    REQUIRE_OK(gc);
    CHECK_EQ(gc->subcommand(), std::optional<std::string>{"gc"});
    CHECK_EQ(gc->value("max-age"), std::optional<std::string>{"30d"});
    CHECK(gc->flag("verbose"));
    CHECK(!gc->positional(0));
    // The parent's options and the subcommand's may come before its name; a value isn't a name.
    auto before = parse_cache({"-v", "--kind", "git", "gc"});
    REQUIRE_OK(before);
    CHECK_EQ(before->subcommand(), std::optional<std::string>{"gc"});
    CHECK_EQ(before->values("kind"), std::vector<std::string>{"git"});
    // Positionals and trailing arguments are the subcommand's.
    auto get = parse_cache({"get", "build.jobs", "--", "x"});
    REQUIRE_OK(get);
    CHECK_EQ(get->positional(0), std::optional<std::string>{"build.jobs"});
    CHECK_EQ(get->trailing(), std::vector<std::string>{"x"});
    CHECK_EQ(get->subcommand_path(), std::vector<std::string>{"get"});
}

TEST_CASE("args: subcommand errors") {
    const auto message = [](const Result<args::Matches>& r) { return r ? std::string{} : r.error().message(); };
    CHECK_EQ(message(parse_cache({})),
             std::string{"`cx cache` needs a subcommand: `info`, `gc` or `get`; see `cx cache --help`"});
    CHECK_EQ(message(parse_cache({"nope"})),
             std::string{"unknown subcommand `nope` for `cx cache` (expected `info`, `gc` or `get`); see `cx cache "
                         "--help`"});
    // Each subcommand has only its own options (plus the parent's), and its required arguments.
    CHECK_EQ(message(parse_cache({"info", "--max-age", "1d"})),
             std::string{"unexpected argument `--max-age` for `cx cache info`; see `cx cache info --help`"});
    CHECK_EQ(message(parse_cache({"get"})), std::string{"missing required argument <KEY> for `cx cache get`"});
    CHECK_ERR(parse_cache({"info", "extra"}));
    CHECK_ERR(parse_cache({"--", "gc"}));
}

TEST_CASE("args: subcommand help") {
    const auto parent = args::help(kCache);
    CHECK(parent.contains("Usage: cx cache [OPTIONS] <COMMAND>"));
    CHECK(parent.contains("Commands:\n  info"));
    CHECK(parent.contains("  gc                        Clean up\n"));
    CHECK(!parent.contains("--max-age"));
    // `cx cache gc --help`: the subcommand's usage and options, then the parent's.
    const std::vector<std::string> argv{"-v", "gc", "--help"};
    const auto gc = args::help(kCache, argv);
    CHECK(gc.starts_with("Clean up\n\nUsage: cx cache gc [OPTIONS]\n"));
    CHECK(gc.find("--max-age") < gc.find("--verbose"));
    CHECK(!gc.contains("Commands:"));
    // An unknown subcommand gets the parent's help.
    const std::vector<std::string> unknown{"nope", "--help"};
    CHECK_EQ(args::help(kCache, unknown), parent);
}
