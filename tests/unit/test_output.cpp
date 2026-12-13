#include "test.hpp"

#include "cx/buildsys/build_output.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/toml.hpp"

using namespace cx;

TEST_CASE("json: escaping and structure") {
    CHECK_EQ(json::quote("plain"), "\"plain\"");
    CHECK_EQ(json::quote("a\"b\\c"), "\"a\\\"b\\\\c\"");
    CHECK_EQ(json::quote("line\nnext\ttab\r"), "\"line\\nnext\\ttab\\r\"");
    CHECK_EQ(json::quote(std::string_view{"\x01\x1f", 2}), "\"\\u0001\\u001f\"");
    CHECK_EQ(json::quote("ünïcode"), "\"ünïcode\"");
    json::Value obj = json::Object{};
    obj.set("b", 1).set("a", json::Array{true, nullptr, "x"}).set("c", json::strings({"y"}));
    CHECK_EQ(obj.dump(), R"({"b":1,"a":[true,null,"x"],"c":["y"]})"); // insertion order
    CHECK_EQ(json::Value{json::Object{}}.dump(), "{}");
    CHECK_EQ(json::Value{json::Array{}}.dump(), "[]");
    CHECK_EQ(json::Value{std::int64_t{-5}}.dump(), "-5");
}

TEST_CASE("build output: progress lines") {
    // Recorded Ninja output.
    const auto ninja = parse_progress("[3/97] Building CXX object CMakeFiles/cx_app.dir/home/me/app/src/parser.cpp.o");
    REQUIRE(ninja.has_value());
    CHECK_EQ(ninja->done, std::optional<int>{3});
    CHECK_EQ(ninja->total, std::optional<int>{97});
    CHECK_EQ(ninja->what, "parser.cpp");
    const auto link = parse_progress("[97/97] Linking CXX executable /home/me/app/target/debug/app");
    REQUIRE(link.has_value());
    CHECK_EQ(link->what, "app");
    // Recorded Make output.
    const auto make = parse_progress("[ 42%] Building C object CMakeFiles/x.dir/src/a.c.o");
    REQUIRE(make.has_value());
    CHECK_EQ(make->percent, std::optional<int>{42});
    CHECK_EQ(make->what, "a.c");
    CHECK(!parse_progress("[build] something").has_value());
    CHECK(!parse_progress("src/a.cpp:1:2: warning: x").has_value());
    CHECK_EQ(strip_ansi("\x1b[32m[ 50%]\x1b[0m Building"), "[ 50%] Building");
}

TEST_CASE("build output: diagnostics") {
    const auto gcc =
        parse_diagnostic("/home/me/app/src/main.cpp:3:9: warning: unused variable 'x' [-Wunused-variable]");
    REQUIRE(gcc.has_value());
    CHECK_EQ(gcc->file, "/home/me/app/src/main.cpp");
    CHECK_EQ(gcc->line, 3);
    CHECK_EQ(gcc->column, 9);
    CHECK_EQ(gcc->level, "warning");
    CHECK_EQ(gcc->message, "unused variable 'x' [-Wunused-variable]");
    const auto windows_path = parse_diagnostic("C:/src/app/main.cpp:10:2: error: expected ';'");
    REQUIRE(windows_path.has_value());
    CHECK_EQ(windows_path->file, "C:/src/app/main.cpp");
    CHECK_EQ(windows_path->level, "error");
    const auto fatal = parse_diagnostic("a.c:1:10: fatal error: nope.h: No such file or directory");
    REQUIRE(fatal.has_value());
    CHECK_EQ(fatal->level, "fatal error");
    CHECK_EQ(fatal->message, "nope.h: No such file or directory");
    const auto msvc = parse_diagnostic("C:\\src\\main.cpp(3,9): warning C4101: 'x': unreferenced local variable");
    REQUIRE(msvc.has_value());
    CHECK_EQ(msvc->file, "C:\\src\\main.cpp");
    CHECK_EQ(msvc->line, 3);
    CHECK_EQ(msvc->column, 9);
    CHECK_EQ(msvc->message, "'x': unreferenced local variable");
    CHECK(!parse_diagnostic("    3 |     int x = 3;").has_value());
    CHECK(!parse_diagnostic("In file included from a.h:1:").has_value());
}

TEST_CASE("build output: chatter") {
    CHECK(is_chatter("gmake[2]: Entering directory '/x'"));
    CHECK(is_chatter("Scanning dependencies of target cx_app"));
    CHECK(is_chatter("ninja: no work to do."));
    CHECK(!is_chatter("FAILED: CMakeFiles/x.o"));
}

TEST_CASE("json: from_toml converts nested tables and arrays") {
    const auto doc = toml::parse(R"(
b = 1
a = { z = "s", y = [true, 2.5, { k = [] }] }
)");
    REQUIRE_OK(doc);
    CHECK_EQ(json::from_toml(*doc).dump(), std::string{R"({"a":{"y":[true,2.5,{"k":[]}],"z":"s"},"b":1})"});
}
