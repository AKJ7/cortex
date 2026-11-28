#include "test.hpp"

#include "cx/formats/toml.hpp"

#include <cstddef>
#include <limits>
#include <ranges>

using namespace cx;

namespace {

/// Looks up a dotted path ("a.b.c"); nullptr if any part is missing.
const toml::Value* at(const toml::Table& table, std::string_view dotted) {
    const toml::Table* current = &table;
    const toml::Value* value = nullptr;
    for (auto part : dotted | std::views::split('.')) {
        if (current == nullptr) {
            return nullptr;
        }
        value = toml::find(*current, std::string_view{part.begin(), part.end()});
        if (value == nullptr) {
            return nullptr;
        }
        current = value->is_table() ? &value->as_table() : nullptr;
    }
    return value;
}

std::string str(const toml::Table& table, std::string_view dotted) {
    const auto* v = at(table, dotted);
    return v != nullptr && v->is_string() ? v->as_string() : "<not a string>";
}

std::int64_t integer(const toml::Table& table, std::string_view dotted) {
    const auto* v = at(table, dotted);
    return v != nullptr && v->is_integer() ? v->as_integer() : std::numeric_limits<std::int64_t>::min();
}

std::size_t array_size(const toml::Table& table, std::string_view dotted) {
    const auto* v = at(table, dotted);
    return v != nullptr && v->is_array() ? v->as_array().size() : 0;
}

} // namespace

TEST_CASE("toml: scalars and tables") {
    const auto doc = toml::parse(R"(
# comment
title = "hello" # trailing comment
count = 42
hex = 0xff
neg = -1_000
pi = 3.14
on = true
literal = 'C:\path'

[package]
name = "demo"
nested.key = "x"

[a.b.c]
d = 1
)");
    REQUIRE_OK(doc);
    CHECK_EQ(str(*doc, "title"), "hello");
    CHECK_EQ(integer(*doc, "count"), 42);
    CHECK_EQ(integer(*doc, "hex"), 255);
    CHECK_EQ(integer(*doc, "neg"), -1000);
    const auto* pi = at(*doc, "pi");
    CHECK(pi != nullptr && pi->is_float() && pi->as_float() > 3.13);
    const auto* on = at(*doc, "on");
    CHECK(on != nullptr && on->is_bool() && on->as_bool());
    CHECK_EQ(str(*doc, "literal"), "C:\\path");
    CHECK_EQ(str(*doc, "package.name"), "demo");
    CHECK_EQ(str(*doc, "package.nested.key"), "x");
    CHECK_EQ(integer(*doc, "a.b.c.d"), 1);
}

TEST_CASE("toml: strings and escapes") {
    const auto doc = toml::parse(R"(
basic = "tab\tquote\"\u00e9"
multi = """
line1
line2"""
trimmed = """a \
    b"""
lit = '''
raw\n'''
)");
    REQUIRE_OK(doc);
    CHECK_EQ(str(*doc, "basic"), "tab\tquote\"\xc3\xa9");
    CHECK_EQ(str(*doc, "multi"), "line1\nline2");
    CHECK_EQ(str(*doc, "trimmed"), "a b");
    CHECK_EQ(str(*doc, "lit"), "raw\\n");
}

TEST_CASE("toml: arrays and inline tables") {
    const auto doc = toml::parse(R"(
list = [1, 2,
  3, # comment
]
deps = { git = "https://x", tag = "v1", opts = ["a", "b"] }
empty = {}
)");
    REQUIRE_OK(doc);
    CHECK_EQ(array_size(*doc, "list"), 3u);
    CHECK_EQ(str(*doc, "deps.tag"), "v1");
    CHECK_EQ(array_size(*doc, "deps.opts"), 2u);
    const auto* empty = at(*doc, "empty");
    CHECK(empty != nullptr && empty->is_table() && empty->as_table().empty());
}

TEST_CASE("toml: array of tables") {
    const auto doc = toml::parse(R"(
[[package]]
name = "a"
[package.extra]
x = 1

[[package]]
name = "b"

[[package]]
name = "c"
)");
    REQUIRE_OK(doc);
    REQUIRE(array_size(*doc, "package") == 3u);
    const auto& packages = at(*doc, "package")->as_array();
    CHECK_EQ(str(packages[0].as_table(), "name"), "a");
    CHECK_EQ(integer(packages[0].as_table(), "extra.x"), 1);
    CHECK_EQ(str(packages[2].as_table(), "name"), "c");
}

TEST_CASE("toml: errors") {
    CHECK_ERR(toml::parse("a = 1\na = 2"));
    CHECK_ERR(toml::parse("[t]\n[t]"));
    CHECK_ERR(toml::parse("a = \"unterminated"));
    CHECK_ERR(toml::parse("a = { b = 1 }\n[a]"));
    CHECK_ERR(toml::parse("a = 1 b = 2"));
    CHECK_ERR(toml::parse("a = nope"));
}

TEST_CASE("toml: error messages carry the location") {
    const auto doc = toml::parse("a = 1\nb = \"x", "cx.toml");
    REQUIRE(!doc);
    CHECK(doc.error().message().starts_with("cx.toml:2:"));
}

TEST_CASE("toml: quoting") {
    CHECK_EQ(toml::quote("a\"b\\c"), "\"a\\\"b\\\\c\"");
    CHECK_EQ(toml::format_key("fmt"), "fmt");
    CHECK_EQ(toml::format_key("a.b"), "\"a.b\"");
    const auto doc = toml::parse("k = " + toml::quote("x\"y\n"));
    REQUIRE_OK(doc);
    CHECK_EQ(str(*doc, "k"), "x\"y\n");
}
