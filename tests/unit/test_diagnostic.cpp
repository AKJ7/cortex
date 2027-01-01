/**
 * @file test_diagnostic.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for errors with a place in a file, and for drawing the source below them.
 */
#include "cx/formats/diff.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/script.hpp"
#include "cx/support/diagnostic.hpp"
#include "cx/support/error.hpp"
#include "test.hpp"

#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

using namespace cx;

namespace {

/// The text an error's span covers; "<none>" without a place.
std::string marked(const Error& error, std::string_view text) {
    const auto& location = error.location();
    return location ? std::string{text.substr(location->span.offset, location->span.length)} : "<none>";
}

std::string toml_mark(std::string_view text) {
    const auto doc = toml::parse(text);
    return doc ? "<parsed>" : marked(doc.error(), text);
}

std::string manifest_mark(std::string_view text) {
    const auto manifest = parse_manifest(text, "/nowhere");
    return manifest ? "<parsed>" : marked(manifest.error(), text);
}

/// The text with an error's fix applied, "?" in front if it isn't for certain; "<no fix>" without one.
std::string fixed(const Error& error, std::string_view text) {
    if (error.location() == nullptr || !error.location()->fix) {
        return "<no fix>";
    }
    const auto& fix = *error.location()->fix;
    std::string out{text};
    // From the back, so that the places of the others stay right.
    for (const auto& [span, replacement] : fix.edits | std::views::reverse) {
        out.replace(span.offset, span.length, replacement);
    }
    return (fix.certain ? "" : "?") + out;
}

std::string toml_fix(std::string_view text) {
    const auto doc = toml::parse(text);
    return doc ? "<parsed>" : fixed(doc.error(), text);
}

/// The fix for what follows a [package] with a name; "<still wrong>" if it doesn't solve the error.
std::string manifest_fix(std::string_view text) {
    const std::string start = "[package]\nname = \"a\"\n";
    const auto manifest = parse_manifest(start + std::string{text}, "/nowhere");
    if (manifest) {
        return "<parsed>";
    }
    const auto out = fixed(manifest.error(), start + std::string{text});
    if (out == "<no fix>") {
        return out;
    }
    const bool guess = out.starts_with('?');
    return parse_manifest(out.substr(guess ? 1 : 0), "/nowhere")
               ? (guess ? "?" : "") + out.substr(start.size() + (guess ? 1 : 0))
               : "<still wrong>";
}

} // namespace

TEST_CASE("diagnostic: TOML errors mark what is wrong") {
    CHECK_EQ(toml_mark("a = 1\nb = nope\n"), "nope");
    CHECK_EQ(toml_mark("a = 1\na = 2\n"), "a");
    CHECK_EQ(toml_mark("[t]\n[t] # again\n"), "[t]");
    CHECK_EQ(toml_mark("a = 1 b = 2"), "b");
    CHECK_EQ(toml_mark("a = 1.2.3"), "1.2.3");
    CHECK_EQ(toml_mark("x.y = 1\nx.y.z = 2"), "x.y.z");
    CHECK_EQ(toml_mark("a = \"x"), ""); // at the end of the text
    CHECK_EQ(toml::parse("a = 1\nb = zip\n", "f").error().message(), "f:2:5: invalid value 'zip'; text needs quotes");
}

TEST_CASE("diagnostic: TOML values know their bytes") {
    const std::string_view text = "a = [1, \"two\"] # list\n[t]\nb = { c = true }\n[[u]]\n";
    const auto doc = toml::parse(text);
    REQUIRE_OK(doc);
    const auto of = [&](const toml::Value& value) {
        return std::string{text.substr(value.span().offset, value.span().length)};
    };
    CHECK_EQ(of(doc->find("a")->second), "[1, \"two\"]");
    CHECK_EQ(of(doc->find("a")->second.as_array()[1]), "\"two\"");
    CHECK_EQ(of(doc->find("t")->second), "[t]");
    CHECK_EQ(of(*toml::find_path(*doc, {"t", "b", "c"})), "true");
    CHECK_EQ(of(doc->find("u")->second.as_array()[0]), "[[u]]");
}

TEST_CASE("diagnostic: manifest errors mark the value") {
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\nversion = 1\n"), "1");
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\nversion = \"one\"\n"), "\"one\"");
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\nstandard = 99\n"), "99");
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\n[build]\nbackend = \"make\"\n"), "\"make\"");
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\n[dependencies]\nb = { path = \"b\", tag = \"v1\" }\n"), "\"v1\"");
    // The element of a list, the right one of several tables, and the key when its name is wrong.
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\n[dist]\ntargets = [\"x86_64-linux-gnu\", \"a/b\"]\n"), "\"a/b\"");
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\n[[bin]]\nname = \"x\"\n[[ bin ]]\npath = \"y\"\n"), "[[ bin ]]");
    CHECK_EQ(manifest_mark("[package]\nname = \"a\"\n[dependencies]\n\"1b\" = \"1\"\n"), "\"1b\"");
    // Without a value of its own, the section.
    CHECK_EQ(manifest_mark("[package]\nversion = \"1.0.0\"\n"), "[package]");
}

TEST_CASE("diagnostic: errors have labels, also at related places") {
    const std::string_view manifest = "[package]\nname = \"a\"\n[build]\nbackend = \"make\"\n";
    const auto backend = parse_manifest(manifest, "/nowhere");
    REQUIRE(!backend);
    REQUIRE(backend.error().location() != nullptr);
    CHECK_EQ(backend.error().location()->label, "expected \"cmake\", \"ninja\" or \"auto\"");

    const std::string_view twice = "fmt = \"^11\"\nzlib = \"^1\"\nfmt = \"^10\"\n";
    const auto doc = toml::parse(twice);
    REQUIRE(!doc);
    const auto& location = doc.error().location();
    REQUIRE(location != nullptr);
    CHECK_EQ(location->label, "defined again");
    REQUIRE(location->related.size() == 1);
    CHECK_EQ(location->related[0].first.offset, 0U);
    CHECK_EQ(location->related[0].first.length, 3U);
    const auto drawn = diagnostic::render_source(Error{doc.error()}.in_source("cx.toml", twice));
    CHECK(drawn.contains("cx.toml:3:1")); // the second one is what the error is about
    CHECK(drawn.contains("first defined here"));
    CHECK(drawn.contains("defined again"));

    const std::string_view both =
        "[package]\nname = \"a\"\n[dependencies]\nb = { git = \"u\", tag = \"v1\", branch = \"m\" }\n";
    const auto refs = parse_manifest(both, "/nowhere");
    REQUIRE(!refs);
    CHECK_EQ(marked(refs.error(), both), "\"v1\"");
    CHECK_EQ(refs.error().location()->related.size(), std::size_t{1});
}

TEST_CASE("diagnostic: JSON and diff errors have a place") {
    const std::string_view json = "{\"a\": }";
    const auto parsed = json::parse(json);
    REQUIRE(!parsed);
    CHECK_EQ(marked(parsed.error(), json), "}");

    const std::string_view patch = "--- a/x\n+++ b/x\n@@ nonsense\n";
    const auto files = diff::parse(patch, "x.patch");
    REQUIRE(!files);
    CHECK_EQ(marked(files.error(), patch), "@@ nonsense");
}

TEST_CASE("diagnostic: errors in a script's manifest are placed in the script") {
    const auto mark = [](std::string_view source) {
        const auto manifest = script::parse(source, "/nowhere/a.cpp", "/nowhere");
        return manifest ? "<parsed>" : marked(manifest.error(), source);
    };
    // cx adds `name` after `[package]`, or the whole section.
    CHECK_EQ(mark("// /// cx\n// [package]\n// version = 3\n// ///\nint main() {}\n"), "3");
    CHECK_EQ(mark("#!/x\n// /// cx\n// [dependencies]\n// b = 4\n// ///\n"), "4");
    CHECK_EQ(mark("// /// cx\n// [package]\n// version = zip\n// ///\n"), "zip");
}

TEST_CASE("diagnostic: the innermost place and the first source win") {
    auto error = Error{"bad"}.at({.offset = 4, .length = 1}, "inner").at({.offset = 0, .length = 1}, "outer");
    error = std::move(error).in_source("a.toml", "k = 1\n").in_source("b.toml", "other").with_context("in a");
    REQUIRE(error.location() != nullptr);
    CHECK_EQ(error.location()->label, "inner");
    CHECK_EQ(error.location()->source_name, "a.toml");
    CHECK_EQ(error.message(), "in a: bad");
}

TEST_CASE("diagnostic: the source is drawn below the message") {
    const std::string text = "[package]\nname = \"a\"\nversion = 1\n";
    const auto error = Error{"bad"}.at({.offset = text.find('1'), .length = 1}, "expected a string");
    // Not before the file's text is known.
    CHECK_EQ(diagnostic::render_source(error), "");
    const auto drawn = diagnostic::render_source(Error{error}.in_source("cx.toml", text));
    CHECK(drawn.contains("cx.toml:3:11"));
    CHECK(drawn.contains("version = "));
    CHECK(drawn.contains("expected a string"));
    CHECK(!drawn.contains("[package]")); // one line of context
    CHECK(drawn.ends_with("\n"));
}

TEST_CASE("diagnostic: what isn't fit for a terminal is left out") {
    const auto escape =
        diagnostic::render_source(Error{"bad"}.at({.offset = 0, .length = 1}, "here").in_source("f", "a\x1b]0;x\x07"));
    CHECK(escape.contains("a?]0;x?"));
    const std::string minified(5000, 'x');
    CHECK_EQ(diagnostic::render_source(Error{"bad"}.at({.offset = 9, .length = 1}, "here").in_source("f", minified)),
             "");
    // The end of the text, after its last newline, still has its label.
    const std::string_view cut = "a = [1,\n\n";
    const auto unfinished = toml::parse(cut);
    REQUIRE(!unfinished);
    CHECK(diagnostic::render_source(Error{unfinished.error()}.in_source("f", cut)).contains("expected a value"));
    // The end of an empty file, and a place outside the text.
    CHECK(!diagnostic::render_source(Error{"bad"}.at({}, "here").in_source("f", "")).empty());
    CHECK(
        !diagnostic::render_source(Error{"bad"}.at({.offset = 99, .length = 9}, "here").in_source("f", "a\n")).empty());
}

TEST_CASE("diagnostic: the advice after the semicolon is the help") {
    const auto plain = Error{"`a; b` is bad; write \"c; d\""};
    CHECK_EQ(plain.help(), ""); // without a place, it stays one message
    CHECK_EQ(plain.headline(), plain.message());
    const auto placed = Error{plain}.at({.offset = 0, .length = 1}, "here").with_context("in x; y");
    CHECK_EQ(placed.headline(), "in x; y: `a; b` is bad");
    CHECK_EQ(placed.help(), "write \"c; d\"");
    CHECK_EQ(placed.message(), "in x; y: `a; b` is bad; write \"c; d\"");
    const auto drawn = diagnostic::render_source(Error{placed}.in_source("f", "k = 1\n"));
    CHECK(drawn.contains("  help: write \"c; d\"\n"));
    CHECK(!drawn.contains("fix:"));
}

TEST_CASE("diagnostic: TOML errors have fixes") {
    CHECK_EQ(toml_fix("a = nope # x"), "?a = \"nope\" # x");
    CHECK_EQ(toml_fix("a = hello world\n"), "?a = \"hello world\"\n");
    CHECK_EQ(toml_fix("a = ^11"), "?a = \"^11\"");
    CHECK_EQ(toml_fix("a = >=1.2, <2"), "?a = \">=1.2, <2\"");
    CHECK_EQ(toml_fix("a = { b = >=1.2, <2, c = 1 }"), "?a = { b = \">=1.2, <2\", c = 1 }");
    CHECK_EQ(toml_fix("a = [x, y]"), "?a = [\"x\", y]");
    CHECK_EQ(toml_fix("a = True"), "?a = true");
    CHECK_EQ(toml_fix("a = 'x\n"), "?a = 'x'\n");
    CHECK_EQ(toml_fix("a = \"x"), "?a = \"x\"");
    CHECK_EQ(toml_fix("a = [1 2]"), "?a = [1, 2]");
    CHECK_EQ(toml_fix("acme/zlib = \"1\""), "\"acme/zlib\" = \"1\"");
    // Nothing that is clearly what was meant.
    CHECK_EQ(toml_fix("a = x\"y"), "<no fix>");
    CHECK_EQ(toml_fix("a = b = 1"), "<no fix>");
    CHECK_EQ(toml_fix("a ="), "<no fix>");
    CHECK_EQ(toml_fix("a = 1\na = 2"), "<no fix>");
}

TEST_CASE("diagnostic: manifest errors have fixes that solve them") {
    CHECK_EQ(manifest_fix("version = 1\n"), "version = \"1.0.0\"\n");
    CHECK_EQ(manifest_fix("version = 1.10\n"), "version = \"1.10.0\"\n");
    CHECK_EQ(manifest_fix("version = \"v1.2\"\n"), "version = \"1.2.0\"\n");
    CHECK_EQ(manifest_fix("version = \"one\"\n"), "<no fix>");
    CHECK_EQ(manifest_fix("language = \"c+\"\n"), "?language = \"c++\"\n");
    CHECK_EQ(manifest_fix("language = \"rust\"\n"), "<no fix>");
    CHECK_EQ(manifest_fix("[lib]\nkind = \"sharde\"\n"), "?[lib]\nkind = \"shared\"\n");
    CHECK_EQ(manifest_fix("[build]\nwarnings = \"true\"\n"), "[build]\nwarnings = true\n");
    CHECK_EQ(manifest_fix("[build]\ndefines = \"A\"\n"), "[build]\ndefines = [\"A\"]\n");
    CHECK_EQ(manifest_fix("[build]\ndefines = 3\n"), "[build]\ndefines = [\"3\"]\n");
    CHECK_EQ(manifest_fix("[build]\ndefines = [\"A\", 3]\n"), "[build]\ndefines = [\"A\", \"3\"]\n");
    CHECK_EQ(manifest_fix("[bin]\nname = \"x\"\npath = \"x.cpp\"\n"), "[[bin]]\nname = \"x\"\npath = \"x.cpp\"\n");
    CHECK_EQ(manifest_fix("[features]\ncolor = []\ndefault = [\"colr\"]\n"),
             "?[features]\ncolor = []\ndefault = [\"color\"]\n");
}

TEST_CASE("diagnostic: fixes are drawn as a difference") {
    const std::string_view text = "[package]\nname = \"a\"\nversion = \"1.0\"\n";
    const auto manifest = parse_manifest(text, "/nowhere");
    REQUIRE(!manifest);
    const auto drawn = diagnostic::render_source(Error{manifest.error()}.in_source("cx.toml", text));
    CHECK(drawn.contains("  help: write three numbers"));
    CHECK(drawn.contains("  fix: write all three numbers\n"));
    CHECK(drawn.contains("- version = \"1.0\"\n"));
    CHECK(drawn.contains("+ version = \"1.0.0\"\n"));
    const auto guess = toml::parse("a = nope");
    REQUIRE(!guess);
    CHECK(diagnostic::render_source(Error{guess.error()}.in_source("f", "a = nope")).contains("  possible fix: "));
}

TEST_CASE("diagnostic: a script's fixes are for the script") {
    const std::string_view source = "// /// cx\n// [package]\n// version = \"1.0\"\n// ///\nint main() {}\n";
    const auto manifest = script::parse(source, "/nowhere/a.cpp", "/nowhere");
    REQUIRE(!manifest);
    CHECK_EQ(fixed(manifest.error(), source),
             "// /// cx\n// [package]\n// version = \"1.0.0\"\n// ///\nint main() {}\n");
    CHECK(!manifest.error().help().empty());
}
