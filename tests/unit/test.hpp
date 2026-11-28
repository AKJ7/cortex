#pragma once

// A deliberately tiny test harness, so cx has no third-party dependencies.
// Like cx itself it does not use exceptions: CHECK* records a failure and
// continues, REQUIRE* records a failure and returns from the test case.

#include "cx/support/error.hpp"

#include <format>
#include <functional>
#include <source_location>
#include <string>
#include <vector>

namespace cx::test {

struct Case {
    std::string name;
    std::function<void()> fn;
};

std::vector<Case>& registry();

/// Failure messages of the test case that is currently running.
std::vector<std::string>& failures();

struct Registrar {
    Registrar(std::string name, std::function<void()> fn) { registry().push_back({std::move(name), std::move(fn)}); }
};

inline bool check(bool condition, std::string_view expr, std::source_location loc = std::source_location::current()) {
    if (!condition) {
        failures().push_back(std::format("{}:{}: check failed: {}", loc.file_name(), loc.line(), expr));
    }
    return condition;
}

template <typename A, typename B>
bool check_eq(const A& a, const B& b, std::string_view expr,
              std::source_location loc = std::source_location::current()) {
    if (a == b) {
        return true;
    }
    if constexpr (std::formattable<A, char> && std::formattable<B, char>) {
        failures().push_back(std::format("{}:{}: check failed: {}\n    left:  {}\n    right: {}", loc.file_name(),
                                         loc.line(), expr, a, b));
    } else {
        failures().push_back(std::format("{}:{}: check failed: {}", loc.file_name(), loc.line(), expr));
    }
    return false;
}

template <typename T>
bool check_ok(const Result<T>& result, std::string_view expr,
              std::source_location loc = std::source_location::current()) {
    if (!result) {
        failures().push_back(std::format("{}:{}: expected success: {}\n    error: {}", loc.file_name(), loc.line(),
                                         expr, result.error().message()));
    }
    return result.has_value();
}

template <typename T>
bool check_err(const Result<T>& result, std::string_view expr,
               std::source_location loc = std::source_location::current()) {
    if (result) {
        failures().push_back(std::format("{}:{}: expected an error: {}", loc.file_name(), loc.line(), expr));
    }
    return !result.has_value();
}

} // namespace cx::test

#define CX_CONCAT_INNER(a, b) a##b
#define CX_CONCAT(a, b) CX_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                                                          \
    static void CX_CONCAT(cx_test_fn_, __LINE__)();                                                              \
    static const ::cx::test::Registrar CX_CONCAT(cx_test_reg_, __LINE__){name, CX_CONCAT(cx_test_fn_, __LINE__)}; \
    static void CX_CONCAT(cx_test_fn_, __LINE__)()

#define CHECK(...) ::cx::test::check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__)
#define CHECK_EQ(a, b) ::cx::test::check_eq((a), (b), #a " == " #b)
#define CHECK_OK(result) ::cx::test::check_ok((result), #result)
#define CHECK_ERR(result) ::cx::test::check_err((result), #result)

#define REQUIRE(...)                                                                                             \
    do {                                                                                                         \
        if (!CHECK(__VA_ARGS__))                                                                                 \
            return;                                                                                              \
    } while (false)
#define REQUIRE_OK(result)                                                                                       \
    do {                                                                                                         \
        if (!CHECK_OK(result))                                                                                   \
            return;                                                                                              \
    } while (false)
