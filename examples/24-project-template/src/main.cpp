// Copyright {{year}} the {{name}} authors. SPDX-License-Identifier: {{license}}
#include <{{id}}/{{id}}.hpp>

#include <print>
#include <string_view>

int main(int argc, char **argv) {
    std::println("{}", {{id}}::greet(argc > 1 ? argv[1] : "world"));
}
