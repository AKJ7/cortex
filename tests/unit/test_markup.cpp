/**
 * @file test_markup.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for the command table's long texts: the Markdown subset, its renderings, and the
 *        descriptions attached to cx's commands.
 */
#include "test.hpp"

#include "cx/cli/args.hpp"
#include "cx/cli/cli.hpp"
#include "cx/cli/command_docs.hpp"
#include "cx/cli/manpages.hpp"
#include "cx/cli/markup.hpp"
#include "cx/registry/server.hpp"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

using namespace cx;

TEST_CASE("markup: blocks of a long text") {
    const auto blocks = markup::parse("First line\ncontinued.\n\n- one\n  more\n- two\n\n```console\n$ cx build\n"
                                      "  indented\n```\n\n### Title\n\nLast.");
    REQUIRE(blocks.size() == 6u);
    using Kind = markup::Block::Kind;
    CHECK(blocks[0].kind == Kind::Paragraph);
    CHECK_EQ(blocks[0].text, std::string{"First line continued."});
    CHECK(blocks[1].kind == Kind::Item);
    CHECK_EQ(blocks[1].text, std::string{"one more"});
    CHECK_EQ(blocks[2].text, std::string{"two"});
    CHECK(blocks[3].kind == Kind::Code);
    // Code keeps its lines and their indentation.
    CHECK_EQ(blocks[3].text, std::string{"$ cx build\n  indented"});
    CHECK(blocks[4].kind == Kind::Heading);
    CHECK_EQ(blocks[4].text, std::string{"Title"});
    CHECK_EQ(blocks[5].text, std::string{"Last."});
}

TEST_CASE("markup: inline Markdown as plain text") {
    CHECK_EQ(markup::plain("See [Profiles](../profiles.md#x)."), std::string{"See Profiles."});
    CHECK_EQ(markup::plain("**`--flag`:** the [`cx dist`](#cx-dist) one"), std::string{"`--flag`: the `cx dist` one"});
    // Brackets without a target, and inside code, stay.
    CHECK_EQ(markup::plain("`NAME[FEATURE]` and [features]"), std::string{"`NAME[FEATURE]` and [features]"});
    CHECK_EQ(markup::plain("`[a](b)`"), std::string{"`[a](b)`"});
}

TEST_CASE("markup: wrapping never breaks a code span") {
    CHECK_EQ(markup::wrap("aaa bbb ccc", 7, "", ""), std::string{"aaa bbb\nccc\n"});
    CHECK_EQ(markup::wrap("x `a b c` y", 6, "- ", "  "), std::string{"- x\n  `a b c`\n  y\n"});
    CHECK_EQ(markup::wrap("", 10, "", ""), std::string{});
}

TEST_CASE("markup: the terminal, Markdown and roff forms") {
    const std::string text = "A [link](x.md) here.\n\n- item\n- next\n\n```\ncode\n```\n\n### Sub";
    CHECK_EQ(markup::terminal(text, 80), std::string{"A link here.\n\n- item\n- next\n\n    code\n\nSub\n"});
    // Headings move below the command's level; everything else stays as written.
    CHECK_EQ(markup::markdown("Text.\n\n### Sub\n", 3), std::string{"Text.\n\n#### Sub\n"});
    CHECK_EQ(markup::markdown("```\n### not a heading\n```", 2), std::string{"```\n### not a heading\n```\n"});
    CHECK(markup::markdown("", 2).empty());
    CHECK_EQ(markup::escape_html("target/<TRIPLE>/ `<keep>` NAME[@REQ] a\\b"),
             std::string{"target/&lt;TRIPLE&gt;/ `<keep>` NAME[\\@REQ] a\\\\b"});
    CHECK_EQ(markup::joined("Use it", ""), std::string{"Use it"});
    CHECK_EQ(markup::joined("Use it (default: 1)", "More."), std::string{"Use it (default: 1). More."});
    CHECK_EQ(markup::joined("Values:", "a, b."), std::string{"Values: a, b."});

    args::Command command{"demo", "Do a demo", {}, {{"fast", 0, "", "Quickly"}}, std::nullopt};
    command.description = text;
    command.options[0].details = "See [Speed](speed.md).";
    const auto page = manpages::page(command, "1.0.0").text;
    CHECK(page.contains(".SH DESCRIPTION\nDo a demo\n.PP\nA link here.\n.IP \\(bu 2\nitem\n"));
    CHECK(page.contains(".nf\ncode\n.fi\n"));
    CHECK(page.contains(".SS Sub\n"));
    CHECK(page.contains("\nQuickly. See Speed.\n"));
    // In code, backticks are characters and lines are protected, as written.
    command.description = "```\n- `x` a\\b\n.hidden\n```";
    CHECK(manpages::page(command, "1.0.0").text.contains(".nf\n\\- \\(gax\\(ga a\\eb\n\\&.hidden\n.fi\n"));
}

TEST_CASE("markup: --help adds the description and details, -h doesn't") {
    args::Command command{"demo", "Do a demo", {}, {{"fast", 0, "", "Quickly"}}, std::nullopt};
    command.description = "Demos [things](x.md).";
    command.options[0].details = "Faster than slow.";
    const auto full = args::help(command, {}, true);
    const auto brief = args::help(command, {}, false);
    CHECK(full.contains("Do a demo\n\nDemos things.\n\nUsage:"));
    CHECK(full.contains("Quickly\n                            Faster than slow.\n"));
    CHECK(full.contains("(`-h`: a summary)"));
    CHECK(!brief.contains("Demos things"));
    CHECK(!brief.contains("Faster than slow"));
    CHECK(brief.contains("(`--help`: more details)"));
    // Without anything more to say, both are the same.
    const args::Command plain{"plain", "Nothing more", {}, {}, std::nullopt};
    CHECK_EQ(args::help(plain, {}, true), args::help(plain, {}, false));
}

TEST_CASE("markup: every description names a command, and the commands have theirs") {
    std::set<std::string> known{"help"};
    const auto add = [&](const args::Command& command) {
        known.insert(cli::command_docs::key(command));
        for (const auto& sub : command.subcommands) {
            auto named = sub;
            named.name = command.name + " " + sub.name;
            named.program = command.program;
            known.insert(cli::command_docs::key(named));
        }
    };
    for (const auto& command : cli::command_table()) {
        add(command);
    }
    for (const auto& command : registry::server::command_table()) {
        add(command);
    }
    for (const auto& key : cli::command_docs::keys()) {
        // The key is part of the checked text, so a failure names it.
        CHECK_EQ(key + (known.contains(key) ? "" : ": no such command"), key);
    }
    // The table carries them: `cx why --help` explains build settings.
    const auto table = cli::command_table();
    const auto why = std::ranges::find(table, std::string{"why"}, &args::Command::name);
    REQUIRE(why != table.end());
    CHECK(why->description.contains("### Build settings"));
    const auto cache = std::ranges::find(table, std::string{"config"}, &args::Command::name);
    REQUIRE(cache != table.end());
    const auto set = std::ranges::find(cache->subcommands, std::string{"set"}, &args::Command::name);
    REQUIRE(set != cache->subcommands.end());
    CHECK(set->description.contains("--project"));
}
