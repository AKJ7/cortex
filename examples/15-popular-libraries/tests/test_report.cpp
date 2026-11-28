#include <catch2/catch_test_macros.hpp>

#include <popular_libs/popular_libs.hpp>

TEST_CASE("the report lists the libraries the program was built with") {
    const auto report = popular_libs::build_report("demo");
    CHECK(report.find("\"program\": \"demo\"") != std::string::npos);
    CHECK(report.find("\"fmt\": \"11.") != std::string::npos);
    CHECK(report.find("\"spdlog\": \"1.") != std::string::npos);
    CHECK(report.find("\"nlohmann_json\": \"3.") != std::string::npos);
}

TEST_CASE("the summary counts and names the libraries") {
    const auto text = popular_libs::summary(R"({"libraries": {"a": "1", "b": "2"}})");
    CHECK(text == "2 libraries: a, b");
}

TEST_CASE("asio echoes the text back when the net feature is on") {
    if (const auto reply = popular_libs::echo("ping")) {
        CHECK(*reply == "ping");
    } else {
        SUCCEED("built without the net feature");
    }
}
