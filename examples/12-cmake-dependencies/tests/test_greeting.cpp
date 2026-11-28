#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <cmake_deps/cmake_deps.hpp>

TEST_CASE("the greeting names fmt and the person") {
    const auto text = cmake_deps::greeting("Ada");
    CHECK(text.starts_with("fmt 11."));
    CHECK(text.ends_with("says hello to Ada"));
}
