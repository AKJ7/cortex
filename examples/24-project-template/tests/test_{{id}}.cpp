// Test cases in cx's protocol (`[test] framework = "cx"`): `--cx-list` names them, and the
// program runs the one named in its argument (or all of them, without one).
#include <{{id}}/{{id}}.hpp>

#include <cstdlib>
#include <print>
#include <string_view>

namespace {

bool greets_by_name() {
    return {{id}}::greet("Ada") == "{{greeting}}, Ada!";
}

bool greets_empty_name() {
    return {{id}}::greet("") == "{{greeting}}, !";
}

struct Case {
    std::string_view name;
    bool (*run)();
};

constexpr Case kCases[] = {{"greets_by_name", greets_by_name}, {"greets_empty_name", greets_empty_name}};

} // namespace

int main(int argc, char **argv) {
    const std::string_view arg = argc > 1 ? argv[1] : "";
    bool ok = true;
    for (const auto &c : kCases) {
        if (arg == "--cx-list") {
            std::println("{}", c.name);
        } else if ((arg.empty() || arg == c.name) && !c.run()) {
            std::println(stderr, "failed: {}", c.name);
            ok = false;
        }
    }
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
