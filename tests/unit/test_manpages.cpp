/**
 * @file test_manpages.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of the man pages written from the command table.
 */
#include "test.hpp"

#include "cx/cli/manpages.hpp"

#include <algorithm>
#include <string>
#include <vector>

using namespace cx;

namespace {

/** A command with every kind of entry: a short option, a value with choices, an argument and trailing arguments. */
args::Command build_command() {
    args::Option release{"release", 'r', "", "Build with the `release` profile"};
    args::Option color{"color", 0, "WHEN", "Use colors", false, false, {"auto", "never"}};
    args::Option features{"features", 'F', "LIST", "Features to enable", true};
    args::Option example{"example", 0, "NAME", "Run an example", false, true};
    return {"build",
            "Compile the package",
            {{"FILTER", "Only targets matching this", false}},
            {release, color, features, example},
            "Arguments passed to the program"};
}

bool contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

} // namespace

TEST_CASE("manpages: escaping hyphens, backslashes, backticks and line starts") {
    CHECK_EQ(manpages::escape("--release"), "\\-\\-release");
    CHECK_EQ(manpages::escape("C:\\path"), "C:\\epath");
    CHECK_EQ(manpages::escape("use `cx build` here"), "use \\fBcx build\\fR here");
    // A backtick without a partner is printed, not a font change.
    CHECK_EQ(manpages::escape("it's a ` mark"), "it's a \\(ga mark");
    // Text starting with a dot or quote would be a roff request.
    CHECK_EQ(manpages::escape(".cx/config.toml"), "\\&.cx/config.toml");
    CHECK_EQ(manpages::escape("a\n'b"), "a\n\\&'b");
    CHECK_EQ(manpages::escape("a.b"), "a.b");
}

TEST_CASE("manpages: one command's page") {
    const auto page = manpages::page(build_command(), "1.2.3");
    CHECK_EQ(page.file, "cx-build.1");
    const auto& text = page.text;
    CHECK(text.starts_with(".TH \"CX\\-BUILD\" \"1\" \"\" \"cx 1.2.3\" \"cx Manual\"\n"));
    CHECK(contains(text, ".SH NAME\ncx\\-build \\- Compile the package\n"));
    CHECK(
        contains(text, ".SH SYNOPSIS\n\\fBcx build\\fR [\\fIOPTIONS\\fR] [\\fIFILTER\\fR] [\\-\\- \\fIARGS\\fR...]\n"));
    CHECK(contains(text, ".TP\n\\fI[FILTER]\\fR\nOnly targets matching this\n"));
    CHECK(contains(text, ".TP\n\\fIARGS\\fR...\nArguments passed to the program\n"));
    CHECK(contains(text, ".TP\n\\fB\\-r\\fR, \\fB\\-\\-release\\fR\nBuild with the \\fBrelease\\fR profile\n"));
    CHECK(contains(text, ".TP\n\\fB\\-\\-color\\fR \\fI<WHEN>\\fR\nUse colors (one of \\fBauto\\fR, \\fBnever\\fR)\n"));
    CHECK(contains(text, "\\fB\\-F\\fR, \\fB\\-\\-features\\fR \\fI<LIST>\\fR\nFeatures to enable (repeatable)\n"));
    CHECK(contains(text, "\\fB\\-\\-example\\fR [\\fI<NAME>\\fR]\n"));
    CHECK(contains(text, ".TP\n\\fB\\-h\\fR, \\fB\\-\\-help\\fR\nPrint help.\n"));
    CHECK(contains(text, ".SH SEE ALSO\n\\fBcx\\fR(1)\n"));
    // The URL is never hyphenated where a line breaks.
    CHECK(contains(text, "\\%https://"));
    // No line may start with an unescaped request other than the ones written on purpose.
    CHECK(!contains(text, "\n-"));
}

TEST_CASE("manpages: values and repetition a help text already names are not repeated") {
    args::Option kind{"kind", 0, "KIND", "Only this kind: git or tools (repeatable)", true, false, {"git", "tools"}};
    args::Option color{"color", 0, "WHEN", "Use colors: auto or never", false, false, {"auto", "always", "never"}};
    args::Command command{"cache", "Clean up", {}, {kind, color}, std::nullopt};
    const auto text = manpages::page(command, "1.2.3").text;
    CHECK(contains(text, "\nOnly this kind: git or tools (repeatable)\n"));
    // One value is missing from the help, so the list is added.
    CHECK(contains(text, "\nUse colors: auto or never (one of \\fBauto\\fR, \\fBalways\\fR, \\fBnever\\fR)\n"));
}

TEST_CASE("manpages: subcommands get their own pages, linked both ways") {
    args::Command gc{"gc", "Remove old entries", {}, {{"max-age", 0, "AGE", "How old"}}, std::nullopt};
    args::Command cache{
        "cache", "Show or clean up the cache", {}, {{"dry-run", 0, "", "Change nothing"}}, std::nullopt};
    cache.subcommands = {gc};
    const std::vector<args::Command> table{build_command(), cache};
    args::Command globals{"", "", {}, {{"quiet", 'q', "", "Do not print status"}}, std::nullopt};
    const auto pages = manpages::pages(table, globals, "1.2.3");
    std::vector<std::string> files;
    for (const auto& p : pages) {
        files.push_back(p.file);
    }
    CHECK_EQ(files, (std::vector<std::string>{"cx.1", "cx-build.1", "cx-cache.1", "cx-cache-gc.1"}));
    const auto& main = pages.front().text;
    CHECK(contains(main, ".TP\n\\fBcx\\-build\\fR(1)\nCompile the package\n"));
    CHECK(contains(main, ".TP\n\\fB\\-q\\fR, \\fB\\-\\-quiet\\fR\nDo not print status\n"));
    CHECK(contains(main, ".SH EXIT STATUS\n"));
    const auto& parent = pages[2].text;
    CHECK(contains(parent, ".SH COMMANDS\n.TP\n\\fBcx\\-cache\\-gc\\fR(1)\nRemove old entries\n"));
    CHECK(contains(parent, ".SH SEE ALSO\n\\fBcx\\fR(1),\n\\fBcx\\-cache\\-gc\\fR(1)\n"));
    // The subcommand's page has its parent's options, and points back to the parent.
    const auto& sub = pages[3].text;
    CHECK(contains(sub, "\\fBcx cache gc\\fR [\\fIOPTIONS\\fR]"));
    CHECK(contains(sub, "\\fB\\-\\-max\\-age\\fR \\fI<AGE>\\fR"));
    CHECK(contains(sub, "\\fB\\-\\-dry\\-run\\fR"));
    CHECK(contains(sub, ".SH SEE ALSO\n\\fBcx\\-cache\\fR(1)\n"));
    // Deterministic.
    const auto again = manpages::pages(table, globals, "1.2.3");
    CHECK(std::ranges::equal(pages, again, [](const auto& a, const auto& b) { return a.text == b.text; }));
}
