/**
 * @file test_semver_check.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx semver-check` (roadmap 38): reading AST dumps, comparing APIs, judging bumps.
 *
 * The fixtures are written like Clang's `-ast-dump=json`: pretty-printed, with a
 * location's `file` left out when it is the same as the previous one, and with
 * `includedFrom` objects that don't count as locations.
 */
#include "test.hpp"

#include "cx/commands/semver_check.hpp"
#include "cx/formats/json.hpp"

#include <cstddef>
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
               std::size_t defaults = 0, Object extra = {}) {
    Array inner;
    for (std::size_t i = 0; i < params.size(); ++i) {
        Object p{{"type", type(params[i].second)}};
        if (i + defaults >= params.size()) {
            p.emplace_back("init", "c");
        }
        inner.push_back(node("ParmVarDecl", params[i].first, std::move(p)));
    }
    extra.insert(extra.begin(), {"type", type(fn_type)});
    return node("FunctionDecl", name, std::move(extra), std::move(inner));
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

std::vector<std::string> texts(const std::vector<semver_check::Change>& changes) {
    std::vector<std::string> out;
    for (const auto& line : semver_check::describe(changes, true)) {
        out.push_back(line);
    }
    return out;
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
