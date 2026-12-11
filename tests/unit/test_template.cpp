/**
 * @file test_template.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for project templates (roadmap 54): parsing, sources, placeholders and rendering.
 */
#include "test.hpp"

#include "cx/project/scaffold.hpp"
#include "cx/project/template.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>

using namespace cx;
using Values = std::map<std::string, std::string, std::less<>>;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-template-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

} // namespace

TEST_CASE("template: cx-template.toml") {
    auto t = templates::parse(R"(
[template]
description = "Acme HTTP service"
exclude = ["README.template-authors.md"]

[placeholders.port]
prompt = "Port to listen on"
default = "8080"

[placeholders.owner]
)",
                              "/t");
    REQUIRE_OK(t);
    CHECK_EQ(t->description, std::string{"Acme HTTP service"});
    REQUIRE(t->exclude.size() == 1u);
    REQUIRE(t->placeholders.size() == 2u);
    CHECK_EQ(t->placeholders[0].name, std::string{"owner"}); // sorted
    CHECK(!t->placeholders[0].default_value);
    CHECK(t->placeholders[1].prompt == std::optional<std::string>{"Port to listen on"});

    CHECK_ERR(templates::parse("[placeholders.name]\n", "/t"));           // built in
    CHECK_ERR(templates::parse("[placeholders]\nport = \"80\"\n", "/t")); // not a table
    CHECK_ERR(templates::parse("[template]\nexclude = \"x\"\n", "/t"));   // wrong type
}

TEST_CASE("template: sources") {
    auto dir = templates::parse_source("../templates/service", std::nullopt, std::nullopt, std::nullopt);
    REQUIRE_OK(dir);
    CHECK(dir->git.url.empty());
    CHECK_EQ(dir->dir.generic_string(), std::string{"../templates/service"});

    auto git = templates::parse_source("https://github.com/acme/cx-templates?dir=lib", std::string{"v1"}, std::nullopt,
                                       std::nullopt);
    REQUIRE_OK(git);
    CHECK_EQ(git->git.url, std::string{"https://github.com/acme/cx-templates"});
    CHECK_EQ(git->subdir, std::string{"lib"});
    CHECK(git->git.tag == std::optional<std::string>{"v1"});

    CHECK_OK(templates::parse_source("../repo.git", std::nullopt, std::string{"main"}, std::nullopt));
    CHECK_ERR(templates::parse_source("./dir", std::string{"v1"}, std::nullopt, std::nullopt));
    CHECK_ERR(templates::parse_source("https://h/r", std::string{"v1"}, std::string{"main"}, std::nullopt));
    CHECK_ERR(templates::parse_source("https://h/r?dir=../up", std::nullopt, std::nullopt, std::nullopt));
    CHECK_ERR(templates::parse_source("https://h/r?ref=x", std::nullopt, std::nullopt, std::nullopt));
}

TEST_CASE("template: substitution") {
    const Values values{{"name", "my-svc"}, {"id", "my_svc"}, {"port", "8080"}};
    CHECK_EQ(templates::substitute("{{name}} on {{port}}", values), std::string{"my-svc on 8080"});
    CHECK_EQ(templates::substitute("src/{{id}}/{{id}}.cpp", values), std::string{"src/my_svc/my_svc.cpp"});
    // Other tools' placeholders and unbalanced braces stay as they are.
    CHECK_EQ(templates::substitute("${{ matrix.os }} {{unknown}} {{name", values),
             std::string{"${{ matrix.os }} {{unknown}} {{name"});
    CHECK_EQ(templates::substitute("", values), std::string{});
}

TEST_CASE("template: placeholder values, defines and prompts") {
    templates::Template t;
    t.placeholders = {{.name = "owner", .prompt = std::nullopt, .default_value = std::nullopt},
                      {.name = "port", .prompt = std::nullopt, .default_value = std::string{"8080"}}};
    const Values builtins{{"name", "app"}};

    // Without a terminal, a placeholder with no default needs --define.
    auto missing = templates::values(t, builtins, {}, std::nullopt);
    REQUIRE(!missing);
    CHECK(missing.error().message().find("--define owner=<VALUE>") != std::string::npos);

    auto defined = templates::values(t, builtins, {{"owner", "acme"}, {"port", "9000"}}, std::nullopt);
    REQUIRE_OK(defined);
    CHECK_EQ(defined->find("port")->second, std::string{"9000"});
    CHECK_EQ(defined->find("name")->second, std::string{"app"});

    CHECK_ERR(templates::values(t, builtins, {{"owner", "a"}, {"nope", "1"}}, std::nullopt));
    CHECK_ERR(templates::values(t, builtins, {{"owner", "a"}, {"name", "x"}}, std::nullopt));

    // Answers on a terminal; an empty answer takes the default.
    templates::Ask ask = [](const templates::Placeholder& p) -> std::optional<std::string> {
        return p.name == "owner" ? std::optional<std::string>{"typed"} : std::optional<std::string>{""};
    };
    auto asked = templates::values(t, builtins, {}, ask);
    REQUIRE_OK(asked);
    CHECK_EQ(asked->find("owner")->second, std::string{"typed"});
    CHECK_EQ(asked->find("port")->second, std::string{"8080"});
}

TEST_CASE("template: rendering names, contents, exclude and binary files") {
    TempDir tmp;
    const auto dir = tmp.path / "tpl";
    REQUIRE_OK(fs::write_file(dir / "cx-template.toml", "[template]\nexclude = [\"docs/authors.md\"]\n"));
    REQUIRE_OK(fs::write_file(dir / "cx.toml", "[package]\nname = \"{{name}}\"\n"));
    REQUIRE_OK(fs::write_file(dir / "src" / "{{id}}.cpp", "int {{id}}();\n"));
    REQUIRE_OK(fs::write_file(dir / "docs" / "authors.md", "secret"));
    REQUIRE_OK(fs::write_file(dir / ".git" / "HEAD", "ref"));
    REQUIRE_OK(fs::write_file(dir / "logo.bin", std::string{"\0{{name}}", 9}));
    auto t = templates::load(dir);
    REQUIRE_OK(t);
    auto files = templates::render(*t, {{"name", "my-app"}, {"id", "my_app"}});
    REQUIRE_OK(files);
    REQUIRE(files->size() == 3u);
    CHECK_EQ((*files)[0].path.generic_string(), std::string{"cx.toml"});
    CHECK_EQ((*files)[0].content, std::string{"[package]\nname = \"my-app\"\n"});
    CHECK_EQ((*files)[1].path.generic_string(), std::string{"logo.bin"});
    CHECK((*files)[1].binary);
    CHECK_EQ((*files)[1].content, std::string("\0{{name}}", 9));
    CHECK_EQ((*files)[2].path.generic_string(), std::string{"src/my_app.cpp"});
    CHECK_EQ((*files)[2].content, std::string{"int my_app();\n"});

    // A name that leaves the project is refused.
    REQUIRE_OK(fs::write_file(dir / "{{name}}" / "x", ""));
    CHECK_ERR(templates::render(*t, {{"name", ".."}, {"id", "x"}}));
    CHECK_ERR(templates::load(tmp.path)); // no cx-template.toml
}

TEST_CASE("template: writing never overwrites files and needs a cx.toml") {
    TempDir tmp;
    const auto dir = tmp.path / "app";
    std::vector<templates::File> files{{.path = "cx.toml", .content = "[package]\nname = \"app\"\n"},
                                       {.path = "src/main.cpp", .content = "int main() {}\n"}};
    REQUIRE_OK(scaffold_files(dir, files, false));
    CHECK(fs::exists(dir / "src" / "main.cpp"));
    auto gitignore = fs::read_file(dir / ".gitignore");
    REQUIRE_OK(gitignore);
    CHECK(gitignore->find("/target") != std::string::npos);
    // A second run would overwrite: refused, nothing changed.
    REQUIRE_OK(fs::write_file(dir / "src" / "main.cpp", "mine"));
    CHECK_ERR(scaffold_files(dir, files, false));
    CHECK_EQ(*fs::read_file(dir / "src" / "main.cpp"), std::string{"mine"});
    CHECK_ERR(scaffold_files(tmp.path / "other", {{.path = "README.md", .content = ""}}, false));
}
