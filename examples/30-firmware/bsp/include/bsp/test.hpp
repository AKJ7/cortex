#pragma once

// A test framework for the board, small enough to read: TEST_CASE and CHECK, and the `main()` of
// the test program that includes this file. It speaks cx's test protocol (`framework = "cx"`), so
// `cx test` lists the cases and runs each on its own, on the host and, through semihosting, on
// QEMU's emulated board: `--cx-list` prints their names, a name runs that case, nothing runs all.
#include <bsp/semihosting.hpp>

namespace test {

struct Case {
    const char *name;
    void (*run)();
    Case *next = nullptr;

    Case(const char *case_name, void (*function)());
};

inline Case *first_case = nullptr;
inline Case **next_case = &first_case;
inline int failed_checks = 0;

inline Case::Case(const char *case_name, void (*function)()) : name{case_name}, run{function} {
    *next_case = this;
    next_case = &next;
}

inline std::size_t length(const char *text) {
    std::size_t n = 0;
    while (text[n] != '\0') {
        ++n;
    }
    return n;
}

/// Whether the command line's last argument is `argument`, which may contain spaces: the board
/// gets one line of text that starts with the program's path, not separate arguments.
inline bool ends_with_argument(const char *line, const char *argument) {
    const std::size_t all = length(line);
    const std::size_t size = length(argument);
    if (size > all || (size < all && line[all - size - 1] != ' ')) {
        return false;
    }
    for (std::size_t i = 0; i < size; ++i) {
        if (line[all - size + i] != argument[i]) {
            return false;
        }
    }
    return true;
}

inline void check(bool passed, const char *what) {
    if (!passed) {
        ++failed_checks;
        semihosting::write(what);
    }
}

inline int run(const char *line) {
    if (ends_with_argument(line, "--cx-list")) {
        for (const Case *c = first_case; c != nullptr; c = c->next) {
            semihosting::write(c->name);
            semihosting::write("\n");
        }
        return 0;
    }
    // The longest name wins: "reset" is also the end of "after a reset".
    const Case *only = nullptr;
    for (const Case *c = first_case; c != nullptr; c = c->next) {
        if (ends_with_argument(line, c->name) && (only == nullptr || length(c->name) > length(only->name))) {
            only = c;
        }
    }
    for (const Case *c = first_case; c != nullptr; c = c->next) {
        if (only == nullptr || only == c) {
            const int before = failed_checks;
            c->run();
            semihosting::write(failed_checks == before ? "passed: " : "FAILED: ");
            semihosting::write(c->name);
            semihosting::write("\n");
        }
    }
    return failed_checks == 0 ? 0 : 1;
}

} // namespace test

#define TEST_TEXT_(x) #x
#define TEST_TEXT(x) TEST_TEXT_(x)
#define TEST_JOIN_(a, b) a##b
#define TEST_JOIN(a, b) TEST_JOIN_(a, b)

/// TEST_CASE("what it checks") { ... }
#define TEST_CASE(name)                                                                                                \
    static void TEST_JOIN(test_case_, __LINE__)();                                                                     \
    static test::Case TEST_JOIN(test_entry_, __LINE__){name, TEST_JOIN(test_case_, __LINE__)};                         \
    static void TEST_JOIN(test_case_, __LINE__)()

/// Records a failure and goes on.
#define CHECK(...)                                                                                                     \
    test::check(static_cast<bool>(__VA_ARGS__), __FILE__ ":" TEST_TEXT(__LINE__) ": failed: " #__VA_ARGS__ "\n")

#if __STDC_HOSTED__
int main(int argc, char **argv) {
    return test::run(argc > 1 ? argv[1] : "");
}
#else
int main() {
    static char line[1024];
    if (!semihosting::command_line(line, sizeof line)) {
        semihosting::write("the command line is longer than the test program's buffer\n");
        return 1;
    }
    return test::run(line);
}
#endif
