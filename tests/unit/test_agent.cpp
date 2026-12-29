/**
 * @file test_agent.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of what cx offers coding agents: error kinds and exit codes, `cx help --format`,
 *        the embedded skills and packages' usage notes.
 */
#include "test.hpp"

#include "cx/cli/args.hpp"
#include "cx/cli/cli.hpp"
#include "cx/commands/discover.hpp"
#include "cx/commands/skills.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace cx;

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

Result<int> fails_with(ErrorKind kind) { return fail_kind(kind, "inner"); }

/** Skill files for tests: the texts are kept as bytes, which the files' spans point into. */
struct SkillFiles {
    std::vector<std::vector<unsigned char>> storage;
    std::vector<skills::EmbeddedFile> files;

    explicit SkillFiles(std::initializer_list<std::pair<std::string_view, std::string_view>> entries) {
        storage.reserve(entries.size());
        for (const auto& [path, text] : entries) {
            storage.emplace_back(text.begin(), text.end());
            files.push_back({path, storage.back()});
        }
    }
};

} // namespace

TEST_CASE("agent: every error kind has its own exit code and name") {
    constexpr std::array kinds{ErrorKind::Other,      ErrorKind::Usage,   ErrorKind::Manifest,
                               ErrorKind::Resolution, ErrorKind::Network, ErrorKind::Build,
                               ErrorKind::Test,       ErrorKind::Locked,  ErrorKind::Audit};
    std::set<int> codes;
    std::set<std::string_view> names;
    for (const auto kind : kinds) {
        codes.insert(exit_code(kind));
        names.insert(kind_name(kind));
    }
    CHECK_EQ(codes.size(), kinds.size());
    CHECK_EQ(names.size(), kinds.size());
    CHECK_EQ(exit_code(ErrorKind::Other), 1);
    CHECK_EQ(exit_code(ErrorKind::Usage), 2);
    CHECK_EQ(exit_code(ErrorKind::Manifest), 3);
    CHECK_EQ(exit_code(ErrorKind::Resolution), 4);
    CHECK_EQ(exit_code(ErrorKind::Network), 5);
    CHECK_EQ(exit_code(ErrorKind::Build), 6);
    CHECK_EQ(exit_code(ErrorKind::Test), 7);
    CHECK_EQ(exit_code(ErrorKind::Locked), 8);
    CHECK_EQ(exit_code(ErrorKind::Audit), 9);
    CHECK_EQ(kind_name(ErrorKind::Build), "build-failed");
}

TEST_CASE("agent: the innermost error kind wins, and context keeps it") {
    const auto r = fails_with(ErrorKind::Network)
                       .transform_error(context("while building"))
                       .transform_error(with_kind(ErrorKind::Build));
    REQUIRE(!r);
    CHECK_EQ(r.error().kind(), ErrorKind::Network);
    CHECK_EQ(r.error().message(), "while building: inner");
    const auto other = fails_with(ErrorKind::Other).transform_error(with_kind(ErrorKind::Build));
    CHECK_EQ(other.error().kind(), ErrorKind::Build);
    CHECK_EQ(Error{"plain"}.kind(), ErrorKind::Other);
}

TEST_CASE("agent: every command has help text, and is in the JSON reference") {
    const auto commands = cli::command_table();
    REQUIRE(!commands.empty());
    const auto check = [](const args::Command& command, const std::string& where) {
        // The name is part of the checked text, so a failure says which command it is.
        CHECK_EQ(where + (command.summary.empty() ? ": no summary" : ""), where);
        for (const auto& p : command.positionals) {
            CHECK_EQ(where + " <" + p.name + ">" + (p.help.empty() ? ": no help" : ""), where + " <" + p.name + ">");
        }
        for (const auto& o : command.options) {
            CHECK_EQ(where + " --" + o.long_name + (o.help.empty() ? ": no help" : ""), where + " --" + o.long_name);
        }
    };
    for (const auto& command : commands) {
        check(command, command.name);
        for (const auto& sub : command.subcommands) {
            check(sub, command.name + " " + sub.name);
        }
        const auto json = args::help_json(command).dump();
        CHECK(json.contains(std::format("\"name\":\"{}\"", command.name)));
        CHECK(json.contains("\"options\":["));
    }
}

TEST_CASE("agent: the Markdown reference names values and repetition once") {
    const args::Command command{
        "demo",
        "Do a demo",
        {},
        {{"kind", 0, "KIND", "Only this kind: git or tools (repeatable)", true, false, {"git", "tools"}},
         {"color", 0, "WHEN", "Colors: auto or never", false, false, {"auto", "always", "never"}}},
        std::nullopt};
    const auto text = args::help_markdown(command, 2);
    CHECK(text.contains("| `--kind <KIND>` | Only this kind: git or tools (repeatable) |\n"));
    CHECK(text.contains("| `--color <WHEN>` | Colors: auto or never (one of `auto`, `always`, `never`) |\n"));
}

TEST_CASE("agent: the Markdown reference of one command") {
    args::Command command{"demo",
                          "Do a demo",
                          {{"NAME", "What to demo", true}},
                          {{"release", 'r', "", "Use release | mode"},
                           {"format", 0, "FMT", "The output format", false, false, {"human", "json"}},
                           {"feature", 'F', "LIST", "Features", true}},
                          "Passed on",
                          {{"go", "Start it", {}, {{"fast", 0, "", "Quickly"}}, std::nullopt}}};
    command.description = "Demos things.\n\n### More\n\nSee [Profiles](../profiles.md).";
    command.options[1].details = "See [Output](../output.md).";
    CHECK_EQ(args::help_markdown(command, 2), R"(## cx demo

Do a demo

**Usage:** `cx demo [OPTIONS] <COMMAND> <NAME> [-- <ARGS>...]`

Demos things.

### More

See [Profiles](../profiles.md).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME>` | What to demo |
| `[ARGS]...` | Passed on |

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Use release \| mode |
| `--format <FMT>` | The output format (one of `human`, `json`). See [Output](../output.md). |
| `-F, --feature <LIST>` | Features (repeatable) |
| `-h, --help` | Print help |

**Commands:**

| Command | Description |
| --- | --- |
| `cx demo go` | Start it |

### cx demo go

Start it

**Usage:** `cx demo go [OPTIONS]`

**Options:**

| Option | Description |
| --- | --- |
| `--fast` | Quickly |
| `-r, --release` | Use release \| mode |
| `--format <FMT>` | The output format (one of `human`, `json`). See [Output](../output.md). |
| `-F, --feature <LIST>` | Features (repeatable) |
| `-h, --help` | Print help |
)");
    const auto go = args::subcommand_named(command, std::vector<std::string>{"go"});
    REQUIRE_OK(go);
    CHECK_EQ(go->name, "demo go");
    const auto json = args::help_json(*go).dump();
    CHECK(json.contains(R"("long":"--fast","short":null,"value":null,"help":"Quickly")"));
    const auto missing = args::subcommand_named(command, std::vector<std::string>{"stop"});
    REQUIRE(!missing);
    CHECK_EQ(missing.error().kind(), ErrorKind::Usage);
}

TEST_CASE("agent: skills: descriptions, the list and installing") {
    CHECK_EQ(skills::description("---\nname: a\ndescription: Does things.  \n---\n# A\n"), "Does things.");
    CHECK_EQ(skills::description("# no front matter\ndescription: x\n"), "");
    const SkillFiles skill_files{
        {"a/SKILL.md", "---\nname: a\ndescription: First\n---\n"},
        {"a/references/r.md", "ref\n"},
        {"b/SKILL.md", "---\ndescription: Second\n---\n"},
        {"c/notes.md", "not a skill\n"},
    };
    const auto& files = skill_files.files;
    const auto listed = skills::list(files);
    REQUIRE(listed.size() == 2);
    CHECK_EQ(listed[0].name, "a");
    CHECK_EQ(listed[0].files, 2U);
    CHECK_EQ(listed[1].description, "Second");

    TempDir dir;
    (void)fs::write_file(dir.path / "other" / "SKILL.md", "mine\n");
    const auto written = skills::install(files, dir.path, {"a"});
    REQUIRE_OK(written);
    CHECK_EQ(*written, 2U);
    CHECK_EQ(fs::read_file(dir.path / "a" / "references" / "r.md").value_or(""), "ref\n");
    CHECK(!fs::exists(dir.path / "b"));
    CHECK_EQ(fs::read_file(dir.path / "other" / "SKILL.md").value_or(""), "mine\n");
    const auto unknown = skills::install(files, dir.path, {"zzz"});
    REQUIRE(!unknown);
    CHECK_EQ(unknown.error().kind(), ErrorKind::Usage);

    // The skills of this repository are compiled in.
    const auto embedded = skills::list(skills::embedded());
    CHECK(std::ranges::contains(embedded, std::string{"cx-project"}, &skills::Skill::name));
    for (const auto& skill : embedded) {
        CHECK_EQ(skill.name + (skill.description.empty() ? ": no description" : ""), skill.name);
    }
}

TEST_CASE("agent: the usage section of a README") {
    const auto text = "# lib\n\nIntro.\n\n## Usage\n\n```cpp\n# not a heading\n#include <lib.hpp>\n```\n\n"
                      "### Details\n\nMore.\n\n## License\n\nMIT\n";
    const auto usage = discover::usage_section(text);
    REQUIRE(usage.has_value());
    CHECK_EQ(*usage, "## Usage\n\n```cpp\n# not a heading\n#include <lib.hpp>\n```\n\n### Details\n\nMore.\n");
    CHECK_EQ(discover::usage_section("# USAGE #\nall of it\n").value_or(""), "# USAGE #\nall of it\n");
    CHECK(!discover::usage_section("# lib\n## Usages\nx\n").has_value());
}

TEST_CASE("agent: usage notes from package.usage, else the README") {
    TempDir dir;
    (void)fs::write_file(dir.path / "Readme.md", "# x\n## Usage\nCall `x()`.\n");
    const auto from_readme = discover::usage_notes(dir.path, std::nullopt);
    REQUIRE_OK(from_readme);
    CHECK_EQ(from_readme->value_or(""), "## Usage\nCall `x()`.\n");
    (void)fs::write_file(dir.path / "docs" / "AGENTS.md", "Use the builder.\n");
    const auto declared = discover::usage_notes(dir.path, "docs/AGENTS.md");
    REQUIRE_OK(declared);
    CHECK_EQ(declared->value_or(""), "Use the builder.\n");
    CHECK_ERR(discover::usage_notes(dir.path, "missing.md"));
    TempDir empty;
    const auto none = discover::usage_notes(empty.path, std::nullopt);
    REQUIRE_OK(none);
    CHECK(!none->has_value());
}

TEST_CASE("agent: package.usage names a file inside the package") {
    const auto m = parse_manifest("[package]\nname = \"p\"\nusage = \"docs/../USAGE.md\"\n", "/tmp/p");
    REQUIRE_OK(m);
    CHECK_EQ(m->usage, std::optional<std::string>{"USAGE.md"});
    CHECK_EQ(needed_cx_version(*m).second, "package.usage");
    CHECK_ERR(parse_manifest("[package]\nname = \"p\"\nusage = \"../USAGE.md\"\n", "/tmp/p"));
    CHECK_ERR(parse_manifest("[package]\nname = \"p\"\nusage = \"/etc/passwd\"\n", "/tmp/p"));
}
