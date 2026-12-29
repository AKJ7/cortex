/**
 * @file test_semver_check.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx semver-check`: reading AST dumps, comparing APIs, judging bumps.
 *
 * The fixtures are written like Clang's `-ast-dump=json`: pretty-printed, with a
 * location's `file` left out when it is the same as the previous one, and with
 * `includedFrom` objects that don't count as locations.
 */
#include "test.hpp"

#include "cx/commands/semver_check.hpp"
#include "cx/formats/json.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace cx;
using json::Array;
using json::Object;
using json::Value;

namespace {

constexpr std::string_view kHeader = "/p/include/lib/lib.hpp";

Value loc(std::optional<std::string> file = std::nullopt, std::optional<std::string> included_from = std::nullopt) {
    Object o{{"offset", 1}};
    if (file) {
        o.emplace_back("file", *file);
    }
    o.emplace_back("line", 1);
    if (included_from) {
        o.emplace_back("includedFrom", Object{{"file", *included_from}});
    }
    return o;
}

Value node(std::string_view kind, std::string_view name, Object extra = {}, Array inner = {}, Value location = loc()) {
    Object o{{"id", "0x1"}, {"kind", kind}, {"loc", std::move(location)}, {"range", Object{{"begin", Object{}}}}};
    if (!name.empty()) {
        o.emplace_back("name", name);
    }
    for (auto& member : extra) {
        o.push_back(std::move(member));
    }
    if (!inner.empty()) {
        o.emplace_back("inner", std::move(inner));
    }
    return o;
}

Value type(std::string_view t) { return Object{{"qualType", t}}; }

/// A function with `(name, type)` parameters, the last `defaults` of which have default arguments.
Value function(std::string_view name, std::string_view fn_type, std::vector<std::pair<std::string, std::string>> params,
               std::size_t defaults = 0, Object extra = {}, std::string_view kind = "FunctionDecl") {
    Array inner;
    for (std::size_t i = 0; i < params.size(); ++i) {
        Object p{{"type", type(params[i].second)}};
        if (i + defaults >= params.size()) {
            p.emplace_back("init", "c");
        }
        inner.push_back(node("ParmVarDecl", params[i].first, std::move(p)));
    }
    extra.insert(extra.begin(), {"type", type(fn_type)});
    return node(kind, name, std::move(extra), std::move(inner));
}

Value options(std::vector<std::pair<std::string, std::string>> fields, std::vector<std::string> virtuals) {
    Array inner{node("CXXRecordDecl", "Options", Object{{"isImplicit", true}, {"tagUsed", "struct"}})};
    for (const auto& [name, t] : fields) {
        inner.push_back(node("FieldDecl", name, Object{{"type", type(t)}}));
    }
    for (const auto& v : virtuals) {
        inner.push_back(node("CXXMethodDecl", v, Object{{"type", type("int () const")}, {"virtual", true}}));
    }
    inner.push_back(node("AccessSpecDecl", "", Object{{"access", "private"}}));
    inner.push_back(node("CXXMethodDecl", "hidden", Object{{"type", type("void ()")}}));
    return node("CXXRecordDecl", "Options", Object{{"tagUsed", "struct"}, {"completeDefinition", true}},
                std::move(inner));
}

Value mode(std::vector<std::string> constants) {
    Array inner;
    for (const auto& c : constants) {
        inner.push_back(node("EnumConstantDecl", c, Object{{"type", type("lib::Mode")}}));
    }
    return node("EnumDecl", "Mode", Object{{"scopedEnumTag", "class"}}, std::move(inner));
}

/// A translation unit: the standard library first, then namespace `lib` and an
/// `extern "C"` block from the package's header, then declarations of another file.
std::string dump(Array lib) {
    Array inner{
        node("TypedefDecl", "__int128_t", Object{{"isImplicit", true}, {"type", type("__int128")}}, {}, Object{}),
        node("NamespaceDecl", "std", {}, Array{function("stoi", "int (const char *)", {{"s", "const char *"}})},
             loc("/usr/include/c++/string", std::string{kHeader})),
        node("NamespaceDecl", "lib", {}, std::move(lib), loc(std::string{kHeader}, "/p/target/api.cpp")),
        // No `file`: still the package's header.
        node("LinkageSpecDecl", "", Object{{"language", "C"}},
             Array{function("c_api", "int (const char *)", {{"s", "const char *"}})}),
        // Another file, included from the package's header: not part of its API.
        node("FunctionDecl", "outside", Object{{"type", type("int ()")}}, {},
             loc("/usr/include/z.h", std::string{kHeader})),
        function("also_outside", "int ()", {}),
    };
    Value tu = Object{{"id", "0x0"},
                      {"kind", "TranslationUnitDecl"},
                      {"loc", Object{}},
                      {"range", Object{{"begin", Object{}}}},
                      {"inner", std::move(inner)}};
    return tu.pretty();
}

std::string before_dump() {
    return dump(Array{function("parse", "int (const char *, int)", {{"text", "const char *"}, {"base", "int"}}, 1),
                      function("keep", "int (int)", {{"x", "int"}}), function("scale", "int (int)", {{"x", "int"}}),
                      function("count", "int (int)", {{"x", "int"}}),
                      options({{"a", "int"}, {"timeout", "long"}}, {"size"}), mode({"Fast", "Slow"}),
                      // A `detail` namespace is not part of the API.
                      node("NamespaceDecl", "detail", {}, Array{function("helper", "int ()", {})})});
}

std::string after_dump() {
    return dump(Array{
        function("parse", "int (const char *, int)", {{"text", "const char *"}, {"base", "int"}}, 0),
        function("parse", "int (const char *, int, int)",
                 {{"text", "const char *"}, {"base", "int"}, {"width", "int"}}),
        function("scale", "long (long)", {{"x", "long"}}), function("count", "long (int)", {{"x", "int"}}),
        options({{"a", "int"}, {"b", "int"}, {"timeout", "long"}}, {"size", "extra"}), mode({"Fast", "Medium", "Slow"}),
        node("NamespaceDecl", "detail", {}, Array{function("helper2", "int ()", {})})});
}

Value parameter(std::string_view name, int index) {
    return node("TemplateTypeParmDecl", name, Object{{"tagUsed", "typename"}, {"depth", 0}, {"index", index}});
}

Value method(std::string_view name, std::string_view fn_type,
             std::vector<std::pair<std::string, std::string>> params = {}) {
    return function(name, fn_type, std::move(params), 0, {}, "CXXMethodDecl");
}

/// `template <typename T, typename E> class Box`, with its public members first, then the private ones.
Value box(Array members, Array hidden = {}, std::string_view t = "T", std::string_view e = "E", Array instances = {}) {
    Array inner{node("AccessSpecDecl", "", Object{{"access", "public"}})};
    std::ranges::move(members, std::back_inserter(inner));
    inner.push_back(node("AccessSpecDecl", "", Object{{"access", "private"}}));
    std::ranges::move(hidden, std::back_inserter(inner));
    Array all{
        parameter(t, 0), parameter(e, 1),
        node("CXXRecordDecl", "Box", Object{{"tagUsed", "class"}, {"completeDefinition", true}}, std::move(inner))};
    std::ranges::move(instances, std::back_inserter(all));
    return node("ClassTemplateDecl", "Box", {}, std::move(all));
}

std::vector<std::string> texts(const std::vector<semver_check::Change>& changes) {
    std::vector<std::string> out;
    for (const auto& line : semver_check::describe(changes, true)) {
        out.push_back(line);
    }
    return out;
}

/// What `compare` says about two versions of the declarations in namespace `lib`.
std::vector<std::string> changes_between(Array before, Array after) {
    const auto old_api = semver_check::read_api(dump(std::move(before)), "/p/include");
    const auto new_api = semver_check::read_api(dump(std::move(after)), "/p/include");
    if (!old_api || !new_api) {
        return {"the dump could not be read"};
    }
    return texts(semver_check::compare(*old_api, *new_api));
}

} // namespace

TEST_CASE("semver-check: reading an AST dump keeps only the package's headers") {
    const auto api = semver_check::read_api(before_dump(), "/p/include");
    REQUIRE_OK(api);
    std::vector<std::string> functions;
    for (const auto& [key, fn] : api->functions) {
        functions.push_back(key);
    }
    CHECK(functions == std::vector<std::string>{"c_api(const char *)", "lib::Options::size() const", "lib::count(int)",
                                                "lib::keep(int)", "lib::parse(const char *, int)", "lib::scale(int)"});
    const auto parse = api->functions.find("lib::parse(const char *, int)");
    REQUIRE(parse != api->functions.end());
    CHECK_EQ(parse->second.defaults, 1u);
    CHECK_EQ(parse->second.file, "include/lib/lib.hpp");
    const auto options = api->records.find("lib::Options");
    REQUIRE(options != api->records.end());
    CHECK_EQ(options->second.fields.size(), 2u);
    CHECK(options->second.virtuals == std::vector<std::string>{"size() const"});
    const auto slow = api->enumerators.find("lib::Mode::Slow");
    REQUIRE(slow != api->enumerators.end());
    CHECK_EQ(slow->second.detail, "1");
    CHECK(api->types.contains("lib::Mode"));
    CHECK(!api->types.contains("__int128_t"));
}

TEST_CASE("semver-check: the dump read in pieces gives the same API") {
    const auto text = before_dump();
    semver_check::AstReader reader{"/p/include"};
    for (std::size_t pos = 0; pos < text.size(); pos += 7) {
        reader.feed(std::string_view{text}.substr(pos, 7));
    }
    const auto pieces = reader.finish();
    const auto whole = semver_check::read_api(text, "/p/include");
    REQUIRE_OK(pieces);
    REQUIRE_OK(whole);
    CHECK_EQ(pieces->functions.size(), whole->functions.size());
    CHECK_EQ(pieces->enumerators.size(), whole->enumerators.size());
}

TEST_CASE("semver-check: changes are classified") {
    const auto before = semver_check::read_api(before_dump(), "/p/include");
    const auto after = semver_check::read_api(after_dump(), "/p/include");
    REQUIRE_OK(before);
    REQUIRE_OK(after);
    const auto changes = semver_check::compare(*before, *after);
    constexpr std::string_view kFile = " (include/lib/lib.hpp)";
    const auto line = [&](std::string_view what, std::string_view text, std::string_view note = "") {
        return std::format("  {:<9} {}{}{}", std::string{what} + ":", text, kFile, note);
    };
    CHECK(texts(changes) ==
          std::vector<std::string>{
              line("removed", "`lib::keep(int)`"),
              line("changed", "`lib::parse(const char *, int)` lost a default argument"),
              line("changed", "`lib::scale(int)` is now `lib::scale(long)`"),
              line("changed", "the type of `lib::count(int)` is now `long (int)` (was `int (int)`)"),
              line("changed", "`struct lib::Options` gained a member before `timeout`", " (ABI)"),
              line("changed", "`struct lib::Options` gained the virtual function `extra() const`", " (ABI)"),
              line("changed", "enumerator `lib::Mode::Slow` is now `2` (was `1`)", " (ABI)"),
              line("added", "`lib::Options::extra() const`"),
              line("added", "`lib::parse(const char *, int, int)`"),
              line("added", "enumerator `lib::Mode::Medium`"),
              line("added", "the member `b` of `struct lib::Options`"),
          });
    // Nothing changed: nothing to report.
    CHECK(semver_check::compare(*before, *before).empty());
}

TEST_CASE("semver-check: types named by their location compare without it") {
    using semver_check::without_locations;
    CHECK_EQ(without_locations("(lambda at /p/include/a.hpp:12:3)"), "(lambda)");
    CHECK_EQ(without_locations("(lambda at /my dir/v1 (old)/a.hpp:12:3) (std::string)"), "(lambda) (std::string)");
    CHECK_EQ(without_locations("pair<(lambda at /a.hpp:1:2), (lambda at /b (1).hpp:3:4)>"), "pair<(lambda), (lambda)>");
    CHECK_EQ(without_locations("(lambda at C:\\\\p\\\\a.hpp:12:3)"), "(lambda)");
    CHECK_EQ(without_locations("lib::(unnamed struct at /p/a.hpp:1:2)"), "lib::(unnamed struct)");
    CHECK_EQ(without_locations("(anonymous enum at /p/a.hpp:1:2) *"), "(anonymous enum) *");
    CHECK_EQ(without_locations("int (const char *, (anonymous namespace)::X)"),
             "int (const char *, (anonymous namespace)::X)");
    CHECK_EQ(without_locations("(lambda at nowhere)"), "(lambda at nowhere)");

    const auto returning = [](std::string_view place) {
        return Array{function("context", std::format("(lambda at {}) (int)", place), {{"x", "int"}})};
    };
    CHECK(changes_between(returning("/a/lib.hpp:5:10"), returning("/b c/x (2)/lib.hpp:5:10")).empty());
    CHECK(changes_between(returning("/a/lib.hpp:5:10"), returning("/a/lib.hpp:9:10")).empty());
}

TEST_CASE("semver-check: the public members of class templates") {
    constexpr std::string_view kFile = " (include/lib/lib.hpp)";
    const auto line = [&](std::string_view what, std::string_view text) {
        return std::format("  {:<9} {}{}", std::string{what} + ":", text, kFile);
    };
    const auto get = [] { return method("get", "T () const"); };
    const auto map = [] { return method("map", "E (T, int)", {{"value", "T"}, {"n", "int"}}); };
    using Lines = std::vector<std::string>;

    CHECK(changes_between({box({get(), map()})}, {box({get(), map()})}).empty());
    CHECK(changes_between({box({get(), map()})}, {box({get()})}) ==
          Lines{line("removed", "`lib::Box<>::map(T, int)`")});
    CHECK(changes_between({box({get()})}, {box({get(), map()})}) == Lines{line("added", "`lib::Box<>::map(T, int)`")});
    // Made private: gone for callers. Private members don't count otherwise.
    CHECK(changes_between({box({get(), map()})}, {box({get()}, {map()})}) ==
          Lines{line("removed", "`lib::Box<>::map(T, int)`")});
    CHECK(changes_between({box({get()}, {map()})}, {box({get()})}).empty());
    CHECK(changes_between({box({map()})}, {box({method("map", "E (T, long)", {{"value", "T"}, {"n", "long"}})})}) ==
          Lines{line("changed", "`lib::Box<>::map(T, int)` is now `lib::Box<>::map(T, long)`")});
    CHECK(changes_between({box({get()})}, {box({method("get", "E () const")})}) ==
          Lines{line("changed", "the type of `lib::Box<>::get() const` is now `E () const` (was `T () const`)")});
}

TEST_CASE("semver-check: what doesn't change a class template's API") {
    const auto members = [](std::string_view t, std::string_view e) {
        return Array{method("get", std::format("{} () const", t)),
                     method("map", std::format("{} ({}, typename {}::type)", e, t, t),
                            {{"value", std::string{t}}, {"n", std::format("typename {}::type", t)}})};
    };
    // Renamed parameters are the same ones, but swapped ones aren't.
    CHECK(changes_between({box(members("T", "E"))}, {box(members("U", "Error"), {}, "U", "Error")}).empty());
    CHECK(!changes_between({box(members("T", "E"))}, {box(members("T", "E"), {}, "E", "T")}).empty());
    // An instantiation only says what the headers happen to use.
    const auto instance = [] {
        return node("ClassTemplateSpecializationDecl", "Box",
                    Object{{"tagUsed", "class"}, {"completeDefinition", true}}, Array{method("only_int", "int ()")});
    };
    CHECK(changes_between({box(members("T", "E"))}, {box(members("T", "E"), {}, "T", "E", {instance()})}).empty());
    // Nor does the layout count, which depends on the arguments: only that a public member is there.
    const auto field = [](std::string_view name) { return node("FieldDecl", name, Object{{"type", type("T")}}); };
    CHECK(changes_between({box({field("a"), field("b")})}, {box({field("b"), field("a")}, {field("c")})}).empty());
    CHECK_EQ(changes_between({box({field("a"), field("b")})}, {box({field("a")})}).size(), 1u);
}

TEST_CASE("semver-check: what each version bump allows") {
    const auto v = [](std::string_view text) { return *Version::parse(text); };
    const std::vector<semver_check::Change> breaking{
        {.level = semver_check::Level::Api, .what = "removed", .text = "`f()`", .file = "include/f.hpp"}};
    const std::vector<semver_check::Change> added{
        {.level = semver_check::Level::Addition, .what = "added", .text = "`g()`", .file = "include/f.hpp"}};
    const std::vector<semver_check::Change> abi{
        {.level = semver_check::Level::Abi, .what = "changed", .text = "layout", .file = "include/f.hpp"}};

    const auto patch = semver_check::judge("mylib", v("1.4.0"), v("1.4.1"), breaking, false);
    CHECK(!patch.ok);
    CHECK_EQ(patch.needed, "a major");
    CHECK_EQ(patch.message, "`mylib` 1.4.1 has breaking changes for a patch release\n"
                            "  removed:  `f()` (include/f.hpp)\n"
                            "  help: publish it as 2.0.0, or restore the declarations");
    CHECK(!semver_check::judge("mylib", v("1.4.0"), v("1.5.0"), breaking, false).ok);
    CHECK(semver_check::judge("mylib", v("1.4.0"), v("2.0.0"), breaking, false).ok);
    CHECK(semver_check::judge("mylib", v("0.3.2"), v("0.4.0"), breaking, false).ok);
    CHECK(!semver_check::judge("mylib", v("0.3.2"), v("0.3.3"), breaking, false).ok);
    CHECK(semver_check::judge("mylib", v("0.0.3"), v("0.0.4"), breaking, false).ok);
    CHECK(semver_check::judge("mylib", v("1.4.0"), v("2.0.0-beta.1"), breaking, false).ok);

    const auto addition = semver_check::judge("mylib", v("1.4.0"), v("1.4.1"), added, false);
    CHECK(!addition.ok);
    CHECK_EQ(addition.headline, "`mylib` 1.4.1 adds to the API, which a patch release can't");
    CHECK_EQ(addition.help, "help: publish it as 1.5.0");
    CHECK(semver_check::judge("mylib", v("1.4.0"), v("1.5.0"), added, false).ok);
    CHECK(semver_check::judge("mylib", v("0.3.2"), v("0.3.3"), added, false).ok);

    // ABI breaks count for shared libraries only.
    CHECK(semver_check::judge("mylib", v("1.4.0"), v("1.4.1"), abi, false).ok);
    CHECK(!semver_check::judge("mylib", v("1.4.0"), v("1.4.1"), abi, true).ok);
    CHECK_EQ(semver_check::describe(abi, false).front(),
             "  changed:  layout (include/f.hpp) (ABI only: not counted, the library is static)");
}

TEST_CASE("semver-check: abidiff's exit status and report") {
    constexpr std::string_view kLayout = "Functions changes summary: 0 Removed, 1 Changed, 0 Added function\n"
                                         "Variables changes summary: 0 Removed, 0 Changed, 0 Added variable\n"
                                         "\n"
                                         "1 function with some indirect sub-type change:\n";
    constexpr std::string_view kAdded =
        "Functions changes summary: 0 Removed, 0 Changed (3 filtered out), 1 Added function\n"
        "Variables changes summary: 0 Removed, 0 Changed, 0 Added variable\n";
    CHECK_EQ(semver_check::abidiff_summary(kLayout), "Functions changes summary: 0 Removed, 1 Changed, 0 Added "
                                                     "function; Variables changes summary: 0 Removed, 0 Changed, 0 "
                                                     "Added variable");
    CHECK(semver_check::abidiff_level(0, "")->has_value() == false);
    // A changed layout only sets "changed" (4), but breaks the ABI.
    CHECK(semver_check::abidiff_level(4, kLayout).value_or(std::nullopt) == semver_check::Level::Abi);
    CHECK(semver_check::abidiff_level(4, kAdded).value_or(std::nullopt) == semver_check::Level::Addition);
    CHECK(semver_check::abidiff_level(12, kAdded).value_or(std::nullopt) == semver_check::Level::Abi);
    CHECK_ERR(semver_check::abidiff_level(1, ""));
    CHECK_ERR(semver_check::abidiff_level(2, ""));
}

TEST_CASE("semver-check: only what a module unit exports is the API") {
    // `export module u;` with exported and other declarations, as `clang++ -Xclang -ast-dump=json` writes it.
    const std::string dump = R"json({
  "kind": "TranslationUnitDecl",
  "inner": [
    {"kind": "FunctionDecl", "loc": {"file": "/usr/include/x.h", "line": 1}, "range": {},
     "name": "from_header", "type": {"qualType": "int ()"}},
    {"kind": "FunctionDecl", "loc": {"file": "/p/src/u.cppm", "line": 3}, "range": {},
     "name": "internal", "type": {"qualType": "int ()"}},
    {"kind": "ExportDecl", "loc": {"line": 4}, "range": {}, "inner": [
      {"kind": "FunctionDecl", "loc": {"line": 4}, "range": {}, "name": "plain", "type": {"qualType": "int ()"}},
      {"kind": "UsingDecl", "loc": {"line": 5}, "range": {}, "name": "lib::f"}]},
    {"kind": "NamespaceDecl", "loc": {"line": 6}, "range": {}, "name": "api", "inner": [
      {"kind": "FunctionDecl", "loc": {"line": 7}, "range": {}, "name": "hidden", "type": {"qualType": "int ()"}},
      {"kind": "ExportDecl", "loc": {"line": 8}, "range": {}, "inner": [
        {"kind": "FunctionDecl", "loc": {"line": 8}, "range": {}, "name": "shown", "type": {"qualType": "int ()"}}]},
      {"kind": "FunctionDecl", "loc": {"line": 9}, "range": {}, "name": "hidden_too", "type": {"qualType": "int ()"}}]}
  ]
})json";
    const auto api = semver_check::read_api(dump, "/p", semver_check::AstReader::Source::ModuleUnit);
    REQUIRE_OK(api);
    std::vector<std::string> functions;
    for (const auto& [key, fn] : api->functions) {
        functions.push_back(key);
    }
    CHECK_EQ(functions, (std::vector<std::string>{"api::shown()", "plain()"}));
    CHECK(api->types.contains("f")); // `export using lib::f;`
    REQUIRE(api->functions.contains("plain()"));
    CHECK_EQ(api->functions.find("plain()")->second.file, "src/u.cppm");
}
